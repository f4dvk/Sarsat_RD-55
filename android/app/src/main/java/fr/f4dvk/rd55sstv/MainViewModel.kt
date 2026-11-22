package fr.f4dvk.rd55sstv

import android.app.Application
import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import fr.f4dvk.rd55sstv.link.BleTransport
import fr.f4dvk.rd55sstv.link.Link
import fr.f4dvk.rd55sstv.link.Proto
import fr.f4dvk.rd55sstv.link.Transfer
import fr.f4dvk.rd55sstv.link.TransferException
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** Ou en est l'envoi. */
sealed interface Step {
    data object Idle : Step
    data object Searching : Step
    data object Connecting : Step
    data class Sending(val done: Int, val total: Int, val rate: Int = 0) : Step
    data class Done(val message: String) : Step
    data class Failed(val message: String) : Step

    val busy: Boolean get() = this is Searching || this is Connecting || this is Sending
}

data class UiState(
    val hasPhoto: Boolean = false,
    val definition: Definition = Definition.FULL,
    val quality: Int = 60,
    /** L'image telle qu'elle partira. */
    val preview: Bitmap? = null,
    val jpegSize: Int = 0,
    /** Debit mesure au dernier transfert, octets par seconde. */
    val rate: Int = 1400,
    val step: Step = Step.Idle,
)

class MainViewModel(app: Application) : AndroidViewModel(app) {
    private val prefs = app.getSharedPreferences("rd55sstv", Context.MODE_PRIVATE)

    /** Liaison permanente des messages APRS, au niveau de l'application. */
    val messages get() = Link.session

    init {
        Link.init(app)
        // un canal de notification pour les messages reçus par le poste
        val nm = app.getSystemService(Context.NOTIFICATION_SERVICE)
            as android.app.NotificationManager
        nm.createNotificationChannel(
            android.app.NotificationChannel("aprs", "Messages APRS",
                android.app.NotificationManager.IMPORTANCE_HIGH).apply {
                description = "Messages APRS reçus par le poste"
            })
        messages.onMessage = { m ->
            val open = android.app.PendingIntent.getActivity(app, 0,
                app.packageManager.getLaunchIntentForPackage(app.packageName),
                android.app.PendingIntent.FLAG_IMMUTABLE)
            val n = android.app.Notification.Builder(app, "aprs")
                .setSmallIcon(android.R.drawable.stat_notify_chat)
                .setContentTitle("APRS de ${m.src}")
                .setContentText(m.text)
                .setContentIntent(open)
                .setAutoCancel(true)
                .build()
            runCatching { nm.notify((m.at % Int.MAX_VALUE).toInt(), n) }
        }
    }

    /** Destinataire demandé par la carte (bouton Message d'une station). */
    val prefillTo = MutableStateFlow("")

    /** Répertoire de l'application : les destinataires déjà utilisés. */
    private val _contacts = MutableStateFlow(
        prefs.getString("contacts", "")!!.split(',').filter { it.isNotBlank() })
    val contacts: StateFlow<List<String>> = _contacts

    fun rememberContact(call: String) {
        val c = call.uppercase().trim()
        if (c.isEmpty()) return
        val l = (listOf(c) + _contacts.value.filter { it != c }).take(8)
        _contacts.value = l
        prefs.edit().putString("contacts", l.joinToString(",")).apply()
    }

    fun forgetContact(call: String) {
        val l = _contacts.value.filter { it != call }
        _contacts.value = l
        prefs.edit().putString("contacts", l.joinToString(",")).apply()
    }
    private val _state = MutableStateFlow(
        UiState(
            definition = Definition.entries[prefs.getInt("definition", 0).coerceIn(0, Definition.entries.size - 1)],
            quality = prefs.getInt("quality", 60),
            rate = prefs.getInt("rate", 1400),
        )
    )
    val state: StateFlow<UiState> = _state

    private var photo: Bitmap? = null
    private var zoom = 1f
    private var panX = 0f
    private var panY = 0f
    private var jpeg: ByteArray? = null
    private var renderJob: Job? = null
    private var sendJob: Job? = null
    private var activeTransfer: fr.f4dvk.rd55sstv.link.Transfer? = null

    fun open(uri: Uri) {
        viewModelScope.launch {
            val bmp = withContext(Dispatchers.IO) {
                runCatching { Picture.load(getApplication<Application>().contentResolver, uri) }.getOrNull()
            }
            if (bmp == null) {
                _state.update { it.copy(step = Step.Failed("Cette photo ne peut pas être ouverte.")) }
                return@launch
            }
            photo = bmp
            zoom = 1f; panX = 0f; panY = 0f
            _state.update { it.copy(hasPhoto = true, step = Step.Idle) }
            render()
        }
    }

    fun setDefinition(d: Definition) {
        prefs.edit().putInt("definition", d.ordinal).apply()
        _state.update { it.copy(definition = d) }
        render()
    }

    fun setQuality(q: Int) {
        prefs.edit().putInt("quality", q).apply()
        _state.update { it.copy(quality = q) }
        render()
    }

    /** Geste sur l'apercu : deplacement en fractions du cadre, et facteur d'agrandissement. */
    fun gesture(dx: Float, dy: Float, scale: Float) {
        val src = photo ?: return
        val def = _state.value.definition
        val before = Picture.cropRect(src.width, src.height, def, zoom, 0f, 0f)
        zoom = (zoom * scale).coerceIn(1f, 6f)
        val r = Picture.cropRect(src.width, src.height, def, zoom, 0f, 0f)
        // le centre du cadre, en fractions de la photo, suit le doigt
        var cx = 0.5f + panX * (1f - before.width()) / 2f - dx * r.width()
        var cy = 0.5f + panY * (1f - before.height()) / 2f - dy * r.height()
        cx = cx.coerceIn(r.width() / 2f, 1f - r.width() / 2f)
        cy = cy.coerceIn(r.height() / 2f, 1f - r.height() / 2f)
        panX = if (r.width() < 1f) (cx - 0.5f) * 2f / (1f - r.width()) else 0f
        panY = if (r.height() < 1f) (cy - 0.5f) * 2f / (1f - r.height()) else 0f
        render()
    }

    private fun render() {
        val src = photo ?: return
        val s = _state.value
        val z = zoom; val px = panX; val py = panY
        renderJob?.cancel()
        renderJob = viewModelScope.launch {
            val (img, data) = withContext(Dispatchers.Default) {
                val img = Picture.render(src, s.definition, z, px, py)
                img to Picture.jpeg(img, s.quality)
            }
            jpeg = data
            _state.update { it.copy(preview = img, jpegSize = data.size) }
        }
    }

    fun cancel() {
        sendJob?.cancel()
    }

    fun dismiss() {
        _state.update { if (it.step.busy) it else it.copy(step = Step.Idle) }
    }

    fun send() {
        val data = jpeg ?: return
        if (_state.value.step.busy) return
        sendJob = viewModelScope.launch {
            // liaison messages déjà établie : la photo l'emprunte telle quelle
            // (même connexion, MTU négocié) ; sinon, connexion dédiée
            val borrowed = messages.borrowForTransfer()
            val link = borrowed ?: BleTransport(getApplication())
            try {
                if (borrowed == null) {
                    messages.pause()
                    if (!link.bluetoothOn) throw TransferException("Le Bluetooth du téléphone est éteint.")
                    _state.update { it.copy(step = Step.Searching) }
                    if (link.locationNeeded)
                        throw TransferException("Activez la position du téléphone : sur cette version d'Android, la recherche Bluetooth ne voit rien sans elle.")
                    val device = link.find() ?: throw TransferException(when {
                        link.scanError != 0 ->
                            "La recherche Bluetooth a échoué (code ${link.scanError}). Coupez puis rallumez le Bluetooth du téléphone."
                        link.seen == 0 ->
                            "Le téléphone ne voit aucun appareil Bluetooth : vérifiez l'autorisation « Appareils à proximité » de l'application."
                        else ->
                            "Poste introuvable (${link.seen} autres appareils vus). Sur le poste : Service → BT → ON. Fermez aussi toute autre application connectée au poste."
                    })
                    _state.update { it.copy(step = Step.Connecting) }
                    link.connect(device)
                } else {
                    link.boost()      // intervalle court redemandé au téléphone
                    _state.update { it.copy(step = Step.Connecting) }
                }
                val transfer = Transfer(link)
                activeTransfer = transfer
                val info = transfer.hello()
                _state.update { it.copy(step = Step.Sending(0, data.size)) }
                val t0 = System.nanoTime()
                // le téléphone relâche l'intervalle de connexion court : on le
                // redemande tout au long du transfert, sinon le débit s'effondre
                val booster = launch {
                    while (true) { (link as? BleTransport)?.boost(); kotlinx.coroutines.delay(1_500) }
                }
                try {
                    transfer.send(data, Proto.FORMAT_JPEG, info) { done ->
                        val live = (done / ((System.nanoTime() - t0) / 1e9).coerceAtLeast(0.5)).toInt()
                        _state.update { it.copy(step = Step.Sending(done, data.size, live)) }
                    }
                } finally { booster.cancel() }
                val secs = (System.nanoTime() - t0) / 1e9
                val rate = (data.size / secs).toInt().coerceAtLeast(100)
                prefs.edit().putInt("rate", rate).apply()
                _state.update {
                    it.copy(rate = rate, step = Step.Done(
                        "Image dans le poste.\n%d Ko en %.0f s : %d octets/s.".format(
                            (data.size + 512) / 1024, secs, rate)))
                }
            } catch (e: CancellationException) {
                // prévenir le poste : sans ABORT il reste en « transfert actif »
                // et cesse de pousser les stations vers la carte
                runCatching { withContext(kotlinx.coroutines.NonCancellable) { activeTransfer?.abort() } }
                _state.update { it.copy(step = Step.Failed("Envoi annulé. L'ancienne image du poste est perdue : renvoyez une photo, ou remettez le logo (Image).")) }
                throw e
            } catch (e: TransferException) {
                _state.update { it.copy(step = Step.Failed(e.message ?: "Échec de l'envoi.")) }
            } catch (e: Exception) {
                _state.update { it.copy(step = Step.Failed("Échec de l'envoi : ${e.javaClass.simpleName}.")) }
            } finally {
                activeTransfer = null
                if (borrowed != null) messages.endBorrow()
                else {
                    link.close()
                    messages.resume()
                }
            }
        }
    }
}
