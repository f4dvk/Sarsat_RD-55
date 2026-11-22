package fr.f4dvk.rd55sstv.link

import android.content.Context
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.selects.select
import kotlinx.coroutines.withTimeoutOrNull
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

/** Une station APRS entendue par le poste, pour la carte. */
data class Station(
    val src: String,
    val hasPos: Boolean,
    val lat: Double,
    val lon: Double,
    val symTable: Char,
    val symCode: Char,
    val course: Int,        // -1 : absent
    val speed: Int,         // km/h, -1 : absent
    val alt: Int?,          // m
    val distM: Long?,       // depuis le poste
    val brg: Int?,
    val via: String,
    val text: String,
    val at: Long,
    val frames: Int = 1,
    val telemetry: String = "",   // dernière trame de télémétrie (T#…) de la station
)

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
    val stations: Map<String, Station> = emptyMap(),
    val note: String = "",
    val log: List<String> = emptyList(),       // journal BLE (diagnostic), récent en tête
    val traffic: List<String> = emptyList(),   // trafic APRS entendu (stations/télémétrie/statut), récent en tête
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
    @Volatile private var pollFast = false   // interroger vite (station/msg récent)
    @Volatile private var lending = false    // la photo emprunte la liaison : pause du poll
    private var seq = 1

    /* la photo emprunte la liaison établie : demande et fin d'emprunt */
    private val lendCh = Channel<CompletableDeferred<BleTransport>>(1)
    private var lendEnd: CompletableDeferred<Unit>? = null

    /**
     * Prête la liaison connectée au transfert de photo (même connexion,
     * MTU déjà négocié : rien ne coupe) ; null si pas de liaison — le
     * transfert fera alors sa propre connexion.
     */
    suspend fun borrowForTransfer(): BleTransport? {
        if (link == null || _state.value.link != LinkState.Connected) return null
        val ask = CompletableDeferred<BleTransport>()
        if (!lendCh.trySend(ask).isSuccess) return null
        return withTimeoutOrNull(2_000) { ask.await() }
    }

    /** Fin du transfert : la lecture des messages reprend sur la liaison. */
    fun endBorrow() {
        lendEnd?.complete(Unit)
    }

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
            var poller: Job? = null
            try {
                _state.update { it.copy(link = LinkState.Searching) }
                if (!t.bluetoothOn) throw TransferException("Bluetooth du téléphone éteint")
                val dev = t.find() ?: throw TransferException(
                    "poste introuvable : Service → BT → ON ?")
                t.connect(dev)
                link = t
                log("connecté au poste")
                _state.update { it.copy(link = LinkState.Connected, note = "") }
                // rattrapage : où en est l'ack (le poste a continué sans nous)
                t.write(Proto.frame(Proto.MSGSTATE, nextSeq()))
                // Interrogation régulière : chaque POLL maintient la liaison
                // active et tire un élément (état / station / message). Plus
                // vite quand ça défile, au ralenti sinon. En pause pendant la
                // photo (elle emprunte la liaison).
                pollFast = false
                poller = scope.launch {
                    var fails = 0
                    while (true) {
                        if (!lending) {
                            val ok = runCatching { t.write(Proto.frame(Proto.POLL, nextSeq())) }.isSuccess
                            if (!ok) { if (++fails % 5 == 1) log("POLL écriture en échec") }
                            else fails = 0
                        }
                        // Cadence : assez rapide pour vider les rafales, assez
                        // douce pour ne pas saturer la file d'écriture du
                        // téléphone (~8/s quand ça défile, ~3/s au repos).
                        kotlinx.coroutines.delay(if (pollFast) 120L else 350L)
                    }
                }
                val parser = ReplyParser()
                while (true) {
                    val got = select<Any?> {
                        lendCh.onReceive { it }
                        t.incoming.onReceiveCatching { r -> r.getOrNull() }
                    }
                    when (got) {
                        is CompletableDeferred<*> -> {
                            // la photo prend la liaison ; on suspend le poll et
                            // on attend sa fin
                            val done = CompletableDeferred<Unit>()
                            lendEnd = done
                            lending = true
                            @Suppress("UNCHECKED_CAST")
                            (got as CompletableDeferred<BleTransport>).complete(t)
                            done.await()
                            lending = false
                            // la liaison a pu tomber pendant le transfert
                            t.write(Proto.frame(Proto.MSGSTATE, nextSeq()))
                        }
                        is ByteArray -> for (r in parser.feed(got)) dispatch(r)
                        else -> throw TransferException("liaison coupée")
                    }
                }
            } catch (e: Exception) {
                poller?.cancel()
                lending = false
                if (!wanted) break
                link = null
                runCatching { t.close() }
                log("liaison coupée : ${e.message ?: "?"}")
                _state.update { it.copy(link = LinkState.Lost(e.message ?: "liaison coupée")) }
                delay(5_000)
            }
        }
    }

    private fun nextSeq(): Int { seq = seq % 255 + 1; return seq }

    private val logFmt = SimpleDateFormat("HH:mm:ss", Locale.FRANCE)
    /** Ajoute une ligne horodatée au journal (200 lignes gardées, récent en tête). */
    fun log(line: String) {
        val l = "${logFmt.format(Date())}  $line"
        _state.update { it.copy(log = (listOf(l) + it.log).take(200)) }
    }

    /** Ajoute une ligne au trafic APRS (150 lignes, récent en tête). */
    fun traffic(line: String) {
        val l = "${logFmt.format(Date())}  $line"
        _state.update { it.copy(traffic = (listOf(l) + it.traffic).take(150)) }
    }

    private fun frameName(type: Int): String = when (type and 0x7F) {
        Proto.MSGSTATE -> "ETAT"; Proto.MSGRX -> "MSG"; Proto.STNRX -> "STATION"
        Proto.HELLO -> "HELLO"; Proto.MSGSEND -> "ENVOI"; Proto.RPTSEND -> "REPORT"
        Proto.SARSEND -> "SARSAT"; else -> "0x%02X".format(type)
    }

    private fun str(p: ByteArray, from: Int, len: Int): String {
        var n = 0
        while (n < len && from + n < p.size && p[from + n].toInt() != 0) n++
        return String(p, from, n, Charsets.ISO_8859_1).trim()
    }

    private fun dispatch(r: Reply) {
        val type = r.type and 0x7F
        // Un POLL vide (rien en attente) : on ralentit, pas de log (trop de bruit).
        if (type == Proto.POLL) { pollFast = false; return }
        // Une trame vient d'arriver : on interroge plus vite pour vider la file.
        if (type == Proto.STNRX || type == Proto.MSGRX || type == Proto.TRAFFIC) pollFast = true
        // Trafic APRS décodé (toute trame entendue) : on l'ajoute au flux, et
        // on garantit une entrée Station (le trafic est fiable ; un STNRX perdu
        // ne doit pas faire disparaître la station de la liste). Le STNRX, lui,
        // y ajoutera la position et le symbole pour la carte.
        if (type == Proto.TRAFFIC) {
            val line = String(r.payload, Charsets.ISO_8859_1).trim()
            traffic(line)
            if (!line.contains(">")) {                 // pas un message
                // "src KIND content" : on sépare l'indicatif, le type et le texte
                val parts = line.split(" ", limit = 3)
                val src = parts.getOrNull(0)?.trim() ?: ""
                val kind = parts.getOrNull(1) ?: ""
                val content = parts.getOrNull(2)?.trim() ?: ""
                if (src.isNotEmpty()) {
                    val isTlm = kind == "TLM" || content.startsWith("T#")
                    val now = System.currentTimeMillis()
                    _state.update { st ->
                        val old = st.stations[src]
                        val merged = if (old != null) old.copy(
                            at = now, frames = old.frames + 1,
                            telemetry = if (isTlm && content.isNotBlank()) content else old.telemetry,
                            // le texte vient du Trafic (le STNRX ne le porte plus)
                            text = if (!isTlm && content.isNotBlank()) content else old.text,
                        ) else Station(src, false, 0.0, 0.0, '/', ' ', -1, -1,
                            null, null, null, "", if (isTlm) "" else content, now, 1,
                            telemetry = if (isTlm) content else "")
                        st.copy(stations = st.stations + (src to merged))
                    }
                }
            }
            return
        }
        val who = if (type == Proto.STNRX || type == Proto.MSGRX) str(r.payload, 0, 10) else ""
        val sym = if (type == Proto.STNRX && r.payload.size > 19)
            "  sym=${(r.payload[18].toInt() and 0xFF).toChar()}${(r.payload[19].toInt() and 0xFF).toChar()}" else ""
        log("← ${frameName(type)} seq=${r.seq} ${r.payload.size}o${if (who.isNotEmpty()) "  $who" else ""}$sym")
        when (type) {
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
            Proto.STNRX -> if (r.payload.size >= 35) {
                val p = r.payload
                fun i32(at: Int) = (p[at].toInt() and 0xFF) or
                    ((p[at + 1].toInt() and 0xFF) shl 8) or
                    ((p[at + 2].toInt() and 0xFF) shl 16) or
                    ((p[at + 3].toInt()) shl 24)
                fun i16(at: Int) = ((p[at].toInt() and 0xFF) or
                    ((p[at + 1].toInt()) shl 8)).toShort().toInt()
                val src = str(p, 0, 10)
                if (src.isNotEmpty()) {
                    val alt = i32(24)
                    // octet 60 (ancien firmware : absent) = position présente
                    val hasPos = if (p.size > 60) p[60].toInt() != 0
                                 else (i32(10) != 0 || i32(14) != 0)
                    val old = _state.value.stations[src]
                    // STNRX = géométrie seule ; le texte/la télémétrie viennent
                    // du Trafic (on les garde). Une trame sans position ne doit
                    // pas écraser la position déjà connue.
                    val stn = if (!hasPos && old != null && old.hasPos) {
                        old.copy(
                            via = str(p, 35, 25).ifBlank { old.via },
                            at = System.currentTimeMillis(),
                            // le STNRX ne compte pas les trames (le Trafic le fait) :
                            // la géométrie est émise 2× par le poste pour fiabiliser
                            frames = old.frames,
                        )
                    } else Station(
                        src = src,
                        hasPos = hasPos,
                        lat = i32(10) / 1e5,
                        lon = i32(14) / 1e5,
                        symTable = (p[18].toInt() and 0xFF).toChar(),
                        symCode = (p[19].toInt() and 0xFF).toChar(),
                        course = i16(20),
                        speed = i16(22),
                        alt = if (alt == Int.MIN_VALUE) null else alt,
                        distM = if (p[34].toInt() != 0) (i32(28).toLong() and 0xFFFFFFFFL) else null,
                        brg = if (p[34].toInt() != 0)
                            ((p[32].toInt() and 0xFF) or ((p[33].toInt() and 0xFF) shl 8)) else null,
                        via = str(p, 35, 25),
                        text = old?.text ?: "",
                        at = System.currentTimeMillis(),
                        // le Trafic est l'unique compteur de trames (STNRX émis 2×)
                        frames = old?.frames ?: 0,
                        telemetry = old?.telemetry ?: "",
                    )
                    _state.update { it.copy(stations = it.stations + (src to stn)) }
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
