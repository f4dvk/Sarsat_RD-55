package fr.f4dvk.rd55sstv.link

import android.content.Context
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

/** Etat de la machine a messages du poste (rtx/aprsmsg.h). */
data class AckState(
    val state: Int = 0,          // 0 rien, 1 en attente d'ack, 2 ack recu, 3 sans ack
    val kind: Int = 0,           // 0 report 121, 1 balise 406, 2 message libre
    val seq: Int = 0,
    val tries: Int = 0,
    val to: String = "",
) {
    val label: String get() = when (state) {
        1 -> "n°%02d envoyé %d/3 → %s, attente d'ack".format(seq, tries, to)
        2 -> "n°%02d ACQUITTÉ par %s".format(seq, to)
        3 -> "n°%02d sans ack (%s)".format(seq, to)
        else -> "rien d'envoyé"
    }
}

/** Un message APRS reçu par le poste, adressé à son indicatif. */
data class RxMsg(val src: String, val no: String, val text: String, val at: Long)

sealed interface LinkState {
    data object Off : LinkState
    data object Searching : LinkState
    data object Connected : LinkState
    data class Lost(val reason: String) : LinkState
}

data class MsgUi(
    val link: LinkState = LinkState.Off,
    val ack: AckState = AckState(),
    val received: List<RxMsg> = emptyList(),
    val note: String = "",
)

/**
 * Liaison permanente avec le poste pour les messages APRS : connexion,
 * requête d'état (le poste renvoie où en est l'ack, même après une coupure),
 * puis écoute des trames spontanées (état, messages reçus). Reconnexion
 * automatique tant que la session est demandée.
 */
class MessagesSession(private val context: Context, private val scope: CoroutineScope) {
    private val _state = MutableStateFlow(MsgUi())
    val state: StateFlow<MsgUi> = _state

    /** Appelé à chaque message reçu (pour la notification Android). */
    var onMessage: ((RxMsg) -> Unit)? = null

    private var job: Job? = null
    @Volatile private var link: BleTransport? = null
    @Volatile private var wanted = false
    private var seq = 1

    val active: Boolean get() = wanted

    fun start() {
        if (wanted) return
        wanted = true
        job = scope.launch { loop() }
    }

    fun stop() {
        wanted = false
        job?.cancel()
        job = null
        runCatching { link?.close() }
        link = null
        _state.update { it.copy(link = LinkState.Off) }
    }

    /** Coupe la liaison le temps d'un transfert de photo, puis reprend. */
    fun pause() {
        job?.cancel()
        job = null
        runCatching { link?.close() }
        link = null
        if (wanted) _state.update { it.copy(link = LinkState.Lost("photo en cours")) }
    }

    fun resume() {
        if (wanted && job == null) job = scope.launch { loop() }
    }

    private suspend fun loop() {
        while (wanted) {
            val t = BleTransport(context)
            try {
                _state.update { it.copy(link = LinkState.Searching) }
                if (!t.bluetoothOn) throw TransferException("Bluetooth du téléphone éteint")
                val dev = t.find() ?: throw TransferException(
                    "poste introuvable : Service → BT → ON ?")
                t.connect(dev)
                link = t
                _state.update { it.copy(link = LinkState.Connected, note = "") }
                // rattrapage : où en est l'ack (le poste a continué sans nous)
                t.write(Proto.frame(Proto.MSGSTATE, nextSeq()))
                val parser = ReplyParser()
                for (chunk in t.incoming) {
                    for (r in parser.feed(chunk)) dispatch(r)
                }
                throw TransferException("liaison coupée")
            } catch (e: Exception) {
                if (!wanted) break
                link = null
                runCatching { t.close() }
                _state.update { it.copy(link = LinkState.Lost(e.message ?: "liaison coupée")) }
                delay(5_000)
            }
        }
    }

    private fun nextSeq(): Int { seq = seq % 255 + 1; return seq }

    private fun str(p: ByteArray, from: Int, len: Int): String {
        var n = 0
        while (n < len && from + n < p.size && p[from + n].toInt() != 0) n++
        return String(p, from, n, Charsets.ISO_8859_1).trim()
    }

    private fun dispatch(r: Reply) {
        when (r.type and 0x7F) {
            Proto.MSGSTATE -> if (r.payload.size >= 14) {
                val a = AckState(
                    state = r.payload[0].toInt() and 0xFF,
                    kind = r.payload[1].toInt() and 0xFF,
                    seq = r.payload[2].toInt() and 0xFF,
                    tries = r.payload[3].toInt() and 0xFF,
                    to = str(r.payload, 4, 10),
                )
                _state.update { it.copy(ack = a) }
            }
            Proto.MSGRX -> if (r.payload.size >= 18) {
                val m = RxMsg(
                    src = str(r.payload, 0, 10),
                    no = str(r.payload, 10, 8),
                    text = str(r.payload, 18, r.payload.size - 18),
                    at = System.currentTimeMillis(),
                )
                // une répétition du même message (réessais de l'expéditeur
                // tant que l'ack ne lui est pas parvenu) : ni nouvelle
                // carte, ni nouvelle notification
                val dup = _state.value.received.any {
                    it.src == m.src && it.text == m.text &&
                        (if (m.no.isNotEmpty()) it.no == m.no
                         else m.at - it.at < 120_000)
                }
                if (!dup) {
                    _state.update { it.copy(received = (listOf(m) + it.received).take(50)) }
                    onMessage?.invoke(m)
                }
            }
            Proto.MSGSEND, Proto.RPTSEND, Proto.SARSEND -> if (r.payload.isNotEmpty()) {
                val ok = (r.payload[0].toInt() and 0xFF) == Proto.OK
                _state.update {
                    it.copy(note = if (ok) "" else
                        "le poste a refusé l'envoi : indicatif (Call) réglé ? mode FM ?")
                }
            }
        }
    }

    private suspend fun send(type: Int, payload: ByteArray): Boolean {
        val t = link ?: return false
        return runCatching { t.write(Proto.frame(type, nextSeq(), payload)) }.isSuccess
    }

    /** Message libre : destinataire (9 caractères au plus) et texte (67, norme APRS). */
    suspend fun sendMessage(to: String, text: String): Boolean {
        val p = ByteArray(10 + text.length.coerceAtMost(67))
        val tb = to.uppercase().toByteArray(Charsets.ISO_8859_1)
        System.arraycopy(tb, 0, p, 0, tb.size.coerceAtMost(9))
        val xb = text.toByteArray(Charsets.ISO_8859_1)
        System.arraycopy(xb, 0, p, 10, xb.size.coerceAtMost(67))
        return send(Proto.MSGSEND, p)
    }

    /** Report 121 MHz : signal 0-9 (0 = balise pas entendue), cap 0-359. */
    suspend fun sendReport(sig: Int, dir: Int): Boolean {
        val d = if (sig == 0) 0xFFFF else dir.coerceIn(0, 359)
        return send(Proto.RPTSEND, byteArrayOf(sig.coerceIn(0, 9).toByte(),
            d.toByte(), (d shr 8).toByte()))
    }

    /** Report de la dernière balise 406 décodée par le poste. */
    suspend fun sendSarsat(): Boolean = send(Proto.SARSEND, ByteArray(0))

    /** Retire un message reçu de la liste (l'appui sur sa croix). */
    fun removeReceived(m: RxMsg) {
        _state.update { it.copy(received = it.received.filter { r -> r !== m }) }
    }

    /** Vide la liste des messages reçus. */
    fun clearReceived() {
        _state.update { it.copy(received = emptyList()) }
    }
}
