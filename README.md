# Sarsat_DM-1701

Firmware maison pour le **Baofeng DM-1701** (clone TYT MD-UV380) : radio FM
avec une interface au fonctionnement du firmware UV-K5 F4HWN v6, dans un thème
couleur « HUD », et six décodeurs qui tournent dans la radio sur l'audio plat
du récepteur :

| Mode | Décodage | Fréquence |
|---|---|---|
| SARSAT | balises de détresse 406 MHz, 1ʳᵉ génération (T.001) | 406.025 si hors UHF |
| APRS | AFSK 1200 Bd, AX.25, positions, statuts, messages | 144.800 si hors 144-146 |
| POCSAG | messageries 512 / 1200 / 2400 Bd, numérique et texte | VFO |
| Sonde | radiosondes RS41, M10, M20 (position, télémétrie) | 403.000 si hors 400-406 |
| SSTV | 17 modes : Martin, Scottie, PD, SC2, Robot, N&B | VFO |
| ISM 433 | télécommandes EV1527/PT2262, sondes Nexus, Prologue | 433.920 si hors bande |

Il est construit sur [OpenRTX](https://openrtx.org) (drivers STM32F405,
AT1846S, HR_C6000, écran HX8353E, flash), sans le mode M17. Les décodeurs
viennent des projets [Sarsat_UV-K1-5_RP2040](https://github.com/f4dvk/Sarsat_UV-K1-5_RP2040)
(SARSAT, APRS, radiosondes) et UVLink (POCSAG, détecteur OOK), le SSTV de
[PicoSSTV](https://github.com/dawsonjon/PicoSSTV) (MIT).

> **Réception uniquement dans les modes.** Les décodeurs coupent le PTT. Une
> vraie alerte entendue sur 406 MHz doit être signalée aux autorités SAR
> (CROSS en France).

## Modification matérielle obligatoire

Le STM32 du DM-1701 n'a pas de chemin vers l'audio démodulé : il faut **un fil**
entre la **broche 9 de l'AT1846S** (sortie audio démodulée) et la **broche 18 du
STM32F405 (PC3)**, exactement le fil « RF → MCU » de la modification M17 du
[M17-Project/DM-1701_mod](https://github.com/M17-Project/DM-1701_mod) (étapes 1
à 3 : démontage, fil Kynar, rainure dans le dissipateur). Les autres étapes de
cette modification (micro → MCU, condensateur près du HR_C6000) ne servent qu'à
l'émission M17 et sont **inutiles ici**.

## Retevis RT3S / TYT MD-UV380

Le même firmware existe pour le **RT3S** (clone du TYT MD-UV380, même
électronique que le DM-1701 : STM32F405, AT1846S, HR_C6000, écran 160×128) :
`release/sarsat_rt3s_wrapped.bin`, cible OpenRTX MD-UV3x0, GPS en plus pour
les versions qui en ont un.

- **Modification** : seulement la partie réception de la
  [modification M17 du MD-UV380](https://github.com/OpenRTX/openrtx.github.io/blob/master/M17/mduv380_mods.md) :
  un fil Kynar 30 AWG de l'entrée **ADC_IVINP du HR_C6000** (jonction
  résistance / condensateur sur le dessus de la puce) à la **broche 18 du
  STM32 (PC3)**, en limant une rainure dans le picot du dissipateur. Les
  étapes micro (D102, EC151, C115, résistance de 50 kΩ) ne servent qu'à
  l'émission M17.
- **Touches** : le RT3S n'a pas de touche F2 ; le lanceur de modes s'ouvre
  avec **F1** (annonces vocales coupées, le réglage par défaut) ou par
  **MENU → Modes**.
- **Non testé sur un RT3S** : la loi de volume (registre 0x37 du HR_C6000) et
  les niveaux ont été mesurés sur le DM-1701, à vérifier.

## Compiler

Toolchain Miosix + meson + radio_tool, fournis par l'image Docker d'OpenRTX :

```sh
./build.sh            # les deux firmwares : sarsat_dm1701(_wrapped).bin, sarsat_rt3s(_wrapped).bin
./build.sh dm1701     # DM-1701 seul
./build.sh rt3s       # RT3S seul
./build.sh linux      # émulateur SDL (build_linux/openrtx_linux)
WAV=enregistrement.wav ./build.sh test   # test hôte du moteur SARSAT sur un WAV
make -C tests/decoders                   # banc hôte des six décodeurs (voir plus bas)
```

Taille : ~294 Ko de flash sur 848 Ko, ~23 Ko de RAM statique. Les tampons de
chaque mode ne sont alloués que pendant le mode (SARSAT ~45 Ko, SSTV ~55 Ko
avec l'image, sonde ~30 Ko, les autres moins de 15 Ko).

## Flasher

Le bootloader TYT d'origine reste en place (le firmware est chargé à
`0x0800C000`), le retour au firmware Baofeng est toujours possible.

1. Radio éteinte, maintenir **PTT + touche latérale haute**, allumer : la radio
   est en mode DFU.
2. `radio_tool -d 0 -f -i release/sarsat_dm1701_wrapped.bin`
   (RT3S : `sarsat_rt3s_wrapped.bin`)
   (ou le logiciel de mise à jour Baofeng, ou [dmr.tools](https://dmr.tools)
   avec le `.bin` enveloppé).

Les réglages et le VFO sont stockés dans le secteur 11 de la flash interne.
Après un firmware qui change la structure des réglages (c'est le cas de cette
version : décalage VFO, pas, DCS), ils reviennent une fois aux valeurs par
défaut.

## Affichage

Thème « HUD » commun à tous les écrans, en couleurs vives et contrastées pour
la dalle TFT : fond noir, panneaux bleu nuit à bords fins et coins coupés,
libellés clairs, ambre pour une valeur en cours de modification, barres en
dégradé thermique (bleu, cyan, vert, jaune, orange, rouge).

- **Couleurs** : chaque catégorie du menu a la sienne (Channels cyan, Radio
  vert, Audio ambre, Display violet, Modes magenta, Service orange) pour son
  icône et la barre de titre teintée de ses réglages. Dans les sous-menus,
  chaque réglage a sa propre couleur, d'après ce qu'il règle et non d'après
  sa catégorie (icône, case choisie, valeur, ligne d'aide) : pas en cyan,
  puissance et verrou TX en rouge, tonalités RX en vert, TX en ambre et
  orange, mémoires en bleu, luminosité en jaune, batterie en vert-jaune,
  DbmVHF en vert et DbmUHF en violet comme les bandes du VFO, chaque
  décodeur dans la couleur de son mode, Reset en rouge... Chaque mode a sa
  couleur (SARSAT rouge orangé, APRS magenta, POCSAG ambre, Sonde vert, SSTV
  violet, ISM cyan) dans le lanceur et sur son écran. Sur l'écran VFO / MR, la
  bande donne la teinte de la fréquence, du bandeau et des coins : VHF vert,
  UHF violet, ailleurs orange ; pas en ambre, squelch en vert ou rouge, largeur
  en violet (12,5 kHz en ambre).
- **Barre d'état** : capsule du mode ou du menu, verrou, jauge batterie avec
  le pourcentage de charge à côté (couleur de la jauge : vert, jaune sous
  40 %, rouge sous 20 %) et la tension devant (MENU → Display → BatTxt :
  VOLT+% par défaut, ou PERCENT pour le pourcentage seul) ; l'heure quand il
  reste la place après le titre (elle est toujours en bas de l'écran VFO).
- **VFO / MR**, style HUD futuriste : fond bleu nuit, traits fins et coins
  de visée, néon cyan et magenta, polices lissées (anti-aliasing) avec halo :
  Oxanium pour la fréquence et les valeurs, Rajdhani pour les textes (SIL Open
  Font License, `tools/fonts/`, générées par `tools/fonts.py`). Bandeau : onglet
  VFO / MR n, mode et bande, verrou, batterie. Ligne d'état : RX (vert) / TX
  (magenta) / STBY, fréquence d'émission si décalage, tonalité, sens du
  décalage, puissance. Fréquence en gros chiffres à halo dans un cadre à coins,
  « RX FREQ » ou le nom du canal. Mesures STEP / SQL / OFS (ou BW). Valeur S
  et dBm, puis le spectre audio ou un S-mètre de 22 segments inclinés du cyan
  au magenta avec maintien de crête. Comme sur l'UV-K5, le signal n'est
  affiché que squelch ouvert (« -- » et « --- dBm » sinon). Bas d'écran : APRS
  en fond et nombre de trames, heure.
- **Spectre audio** (MENU → Display → Spectre, ON par défaut) : à la place de
  la barre du S-mètre (une fine barre segmentée de 3 px garde le signal reçu,
  avec maintien de crête, au-dessus du spectre), 51 barres de ~77 Hz de 0 à 4 kHz (repères 1 à
  4 kHz), en dégradé thermique du bas vers le haut, crêtes en blanc qui
  retombent lentement. Il est calculé sur l'audio du discriminateur prise
  avant le squelch (FFT 512 points à 13,2 kHz, 3 raies de 25,8 Hz par barre,
  ~16 spectres par seconde, échelle fixe de -60 à -6 dB de la
  pleine échelle de l'ADC), il tourne donc aussi squelch fermé (souffle). La
  capture est la même que celle de l'APRS en fond, arrêtée en émission ; OFF
  rend la barre du S-mètre.
- **Luminosité** (MENU → Display → **BLMax**, 5 à 100 %) : le rétroéclairage
  du DM-1701 / RT3S est sur une broche sans sortie PWM et OpenRTX le laissait
  en tout ou rien (BLMax sans effet) ; il est maintenant modulé par
  interruption de timer à 1 kHz (sans scintillement visible, charge
  négligeable). Ce découpage du courant des LED s'entendait en émission
  (bruit numérique) et pouvait laisser des impulsions sur l'entrée des
  décodeurs : à 100 % il n'y a plus de découpage (rétroéclairage en continu),
  et pendant l'émission le rétroéclairage reste allumé en continu quel que
  soit BLMax.
- **Extinction de l'écran** (MENU → Display → BLTime, 5 s à 1 h ou OFF) : comme
  sur l'UV-K5, le rétroéclairage s'éteint après ce temps sans touche, se
  rallume sur une touche, en émission ou à l'ouverture du squelch. Dans les
  modes (SARSAT, APRS, POCSAG, Sonde, SSTV, ISM), seul un décodage le
  rallume et relance le temps (trame, balise, lignes SSTV) : une porteuse ou
  le squelch ouvert ne le gardent plus allumé. En FM sur 144-148 MHz avec
  l'APRS en fond, comme le « Light on frame » de la v6 : voir AprsBL.
- **Menus** : grille d'icônes pour les catégories, puis une tuile par
  réglage (icône, nom, valeur courte), six par page avec des points de page ;
  la ligne du bas répète la valeur complète du réglage sélectionné.

![VFO](docs/screenshots/01_vfo.png) ![Saisie](docs/screenshots/02_saisie.png) ![VFO VHF, APRS en fond](docs/screenshots/18_vfo_aprs.png)
![Spectre, souffle squelch fermé](docs/screenshots/22_vfo_spectre_souffle.png) ![Spectre, tons 1, 2, 3 et 3,9 kHz](docs/screenshots/23_vfo_spectre_tons.png)
![Menu](docs/screenshots/04_menu_icones.png) ![Channels](docs/screenshots/05_menu_channels.png) ![Modes](docs/screenshots/25_modes_couleurs.png)

## Fréquence et menu, comme la v6

- **Saisie** : on ne tape qu'**une** fréquence, 6 chiffres MHz.kHz
  (`1 4 5 5 0 0` = 145.500). La radio s'accorde à chaque chiffre (chiffres
  manquants lus comme 0), la fréquence est ramenée dans les bandes et
  arrondie au pas. La saisie se termine au 6ᵉ chiffre, sur **MENU**, ou 2,7 s
  après le dernier chiffre ; **EXIT** efface le dernier chiffre, et rend la
  fréquence de départ quand il n'en reste plus.
- **Émission** : la fréquence d'émission suit le décalage réglé dans le menu
  (**TxODir** OFF / + / −, **TxOffs**). Un décalage qui sort des bandes bloque
  l'émission au lieu de passer en simplex en silence.
- **Menu** (touche verte) : grille de catégories, **HAUT/BAS** ou **1-6** pour
  choisir, **MENU** pour ouvrir. Dans une catégorie, **HAUT/BAS** passe d'une
  tuile à l'autre (et d'une page à la suivante), **MENU** passe la valeur en
  édition (tuile et valeur en ambre), **HAUT/BAS** la change, **MENU** valide,
  **EXIT** annule.

| Catégorie | Réglages |
|---|---|
| Channels | Step, Power (L 1 W / M 2,5 W / H 5 W), RxCTCS, RxDCS, TxCTCS, TxDCS, TxODir, TxOffs (chiffres DDD.DDD ou HAUT/BAS), W/N, ChList, Banks |
| Radio | Sql, F1Shrt, F1Long, MoShrt, MoLong, F2Shrt, F2Long (boutons latéraux) |
| Audio | Gain RX, Mic, Voice, Gain dec, DAC test, Pot/reg |
| Display | BLMax, BLTime, BatTxt, Spectre, BootNm (nom de l'écran d'allumage) |
| Modes | les six décodeurs, AprsFM, AprsPop, AprsBL |
| Service | SysInf, Time, FrCali, DbmVHF, DbmUHF, BatCal, F Lock, SqlMes, Reset, About |

Depuis un canal mémoire, TxODir et TxOffs agissent sur le canal lui-même ;
depuis le VFO, ils sont gardés dans les réglages comme sur la v6.

### Boutons latéraux programmables (comme l'UV-K5)

Les trois boutons F1, MONI et F2 ont chacun une fonction en appui court et une
en appui long (**MENU → Radio**), sur les écrans VFO / MR. Quand une fonction
longue est définie, la courte part au relâchement du bouton.

| Fonction | Effet |
|---|---|
| OFF | rien |
| MODES | lanceur des modes |
| MACRO | menu macro d'OpenRTX (sur MONI : MONI maintenu + chiffre, appui long = verrouillé) |
| MON | squelch forcé ouvert / normal (« MON » en ambre dans le bandeau) |
| POWER | puissance L → M → H |
| W/N | largeur 25 / 12,5 kHz |
| LOCK | verrouillage du clavier |
| SPEC | spectre audio / barre du S-mètre |
| VFO/MR | bascule VFO ↔ mémoires |
| APRS / SARSAT | ouvre le mode |
| SCREEN | éteint l'écran tout de suite |
| BRIGHT | luminosité 100 / 50 / 20 % |
| VOICE | répète l'annonce vocale |

Par défaut : F1 court = MODES, F1 long = LOCK, MONI = MACRO (comme avant),
F2 court = MODES, F2 long = MON. Dans les modes, F2 garde son rôle de retour
au lanceur. Les fonctions sont rangées dans la fin inutilisée de l'ancien
champ M17 des réglages : pas de remise à zéro.

### Écran d'allumage

Logo HUD (globe, satellite sur son orbite, ondes d'une balise ; dessin
original `tools/splash.py`), le nom en grand avec halo (police Oxanium Bold,
`tools/fonts.py`), le modèle en ambre et les modes chacun dans sa couleur,
1,5 s. Le nom se règle dans **MENU → Display → BootNm** (12 caractères :
lettres, chiffres, - . /) : chiffres comme sur un téléphone (2 = ABC2…),
HAUT/BAS pour tous les caractères, # pour avancer, * pour effacer, MENU pour
enregistrer, EXIT pour annuler ; vide = « MULTIRX ».

![Allumage](docs/screenshots/26_allumage.png) ![Nom](docs/screenshots/27_nom.png) ![Boutons](docs/screenshots/28_boutons.png)

![Édition CTCSS](docs/screenshots/06_edition_ctcss.png) ![Channels page 2](docs/screenshots/07_channels_page2.png)
![Modes](docs/screenshots/16_menu_modes.png) ![Audio](docs/screenshots/17_menu_audio.png)

### Squelch et étalonnages (menu caché de la v6)

- **Squelch** : niveaux **0 à 9** comme la v6 (0 = toujours ouvert). Il ne se
  fie plus au RSSI seul (sans antenne, l'AT1846S lit un RSSI qui ouvrait le
  niveau 1) mais à la **mesure de bruit** de l'AT1846S (octet bas du registre
  0x1B, comme OpenGD77) : une porteuse fait taire le souffle, le bruit chute
  et le squelch s'ouvre. Seuils mesurés sur le DM-1701 (souffle sans antenne
  ~66, signal faible ~62, signal fort ~4, retour au souffle en 0,1 s) :
  ouverture si le bruit reste ≤ 63 au niveau 1 (59, 54, 48, 41, 34, 26, 18,
  10 aux niveaux 2 à 9) pendant 90 ms, fermeture à 2 unités au-dessus du
  seuil ; le même critère allume le voyant de porteuse dans les modes.
- **Squelch en 12,5 kHz (N)** : l'AT1846S y lit le bruit environ 11 dB plus
  bas (seuils d'usine TYT du registre 0x48 : 62/60 en 25 kHz, 51/49 en
  12,5 kHz), le souffle tombe vers 55 et restait sous le seuil du niveau 1 :
  le squelch était toujours ouvert. Table propre au mode N, mêmes niveaux
  ramenés entre le souffle (~55) et le signal fort (~4) : ouverture ≤ 52 au
  niveau 1 (49, 45, 40, 34, 28, 22, 15, 9 aux niveaux 2 à 9). Les modes
  décodeurs restent en 25 kHz. SqlMes indique W ou N à côté du niveau.
- **Service** :

| Réglage | Effet |
|---|---|
| FrCali | calage du quartz de référence, pas de 0,1 ppm (±20 ppm), appliqué à chaque fréquence écrite dans l'AT1846S en réception et en émission ; la ligne du bas donne l'écart en Hz sur la fréquence courante |
| DbmVHF / DbmUHF | correction du RSSI en dB par bande (S-mètre, modes, champ affiché). Le RSSI est lu comme sur la v6 : moyenne sur 0,5 s, affichée deux fois par seconde ; le filtre RSSI interne de l'AT1846S est contourné (comme sur GD-77), il ne suivait qu'environ 7 dB d'un pas de 10 dB jusqu'au changement de fréquence suivant |
| BatCal | correction de la tension batterie, pas de 10 mV (±1 V) |
| F Lock | OFF : émission partout ; HAM : seulement 144-146 et 430-440 MHz |
| SqlMes | écran de mesure : courbes du bruit et du RSSI sur ~14 s (repère chaque seconde, plus long toutes les 5 s), seuils du niveau courant, état ouvert / fermé, niveau moyen du souffle, temps de récupération du bruit après un signal (« recup »), HAUT/BAS change le niveau en direct |

Pour régler le squelch : antenne débranchée, lire le bruit dans **SqlMes**
(il doit rester fermé au niveau 1), puis sur un signal faible noter la valeur
à laquelle il s'ouvre ; ces deux valeurs suffisent à recaler les seuils.

### DCS

Les 104 codes DCS normaux et inversés (D023N … D754I), en réception et en
émission, pour le VFO et pour les canaux mémoire (le codeplug TYT marque le
DCS par les bits 15 et 14 du champ de tonalité). Table et mot de Golay de la
v6 ; séquence de registres de l'AT1846S reprise d'OpenGD77 (bit clock 134,4 Hz
en 0x4A, mot de 23 bits en 0x4B/0x4C, détection par 0x3A, émission par 0x4E,
indicateur de détection en 0x1C). L'AT1846S n'a qu'un jeu de registres de code :
le mot de réception est chargé en réception, celui d'émission en émission.
**Non vérifié sur l'air.**

## APRS en fond, comme la v6

En FM, sur toute fréquence de 144 à 148 MHz (VFO ou canal), la radio décode
l'APRS pendant l'écoute normale, comme la v6 : l'audio du récepteur part aussi
vers l'ADC et le démodulateur APRS tourne en continu, sans seuil d'énergie (le
niveau dépend du Gain RX et de la désaccentuation de la FM ; au banc il décode
encore 12 dB sous le seuil du mode APRS, et 10 min de bruit pur ne donnent
aucune fausse trame). La capture s'arrête pendant l'émission et hors bande.

Deux démodulateurs tournent côte à côte, comme dans les TNC multi-décodeurs
(Dire Wolf) : l'un sur l'audio tel quel, l'autre avec la pente des deux tons
corrigée, une trame entendue par les deux n'étant comptée qu'une fois. En
écoute FM la désaccentuation de l'AT1846S est active (2200 Hz ~5 dB sous
1200 Hz pour un émetteur qui ne pré-accentue pas, digipeaters et igates par
la prise données) : le second chemin la compense. En mode APRS, puce à plat,
il désaccentue pour les émetteurs qui pré-accentuent (AFSK par la prise
micro). Au banc (20 trames, bruit ajouté) : fond VFO, AFSK désaccentuée, 6 →
20 trames à bruit modéré et 6 → 10 à bruit plus fort ; mode APRS, AFSK
pré-accentuée, 17 → 20 ; AFSK à plat inchangée. La v6 restreint aussi l'AFC
du BK4819 sur la bande APRS : l'AT1846S n'a pas de réglage équivalent
documenté. Garder la largeur W (25 kHz) sur 144,800 : en N la déviation
APRS (~3 kHz) est rognée.

- La capsule **APRS n** en bas de l'écran VFO / MR : trames reçues, repère
  magenta vif quand le décodeur voit le canal occupé, « NODEC » en rouge s'il
  ne tourne pas, « n err » en ambre pour les vraies trames (en-tête AX.25
  correct) au CRC faux.
- **Contrôle automatique de gain** : en écoute FM, l'audio capté suit le
  réglage Gain RX (c'est celui du haut-parleur) ; mesuré sur l'air à rms 43 /
  crête ~960 points sur un paquet S9 avec Gain RX baissé, plus rien n'était
  décodé alors que le mode APRS (gain propre) décodait. Les impulsions sont
  maintenant écrêtées à 6 fois le niveau moyen et l'audio ramené à ~400 points
  (gain 1 à 32, ~40 ms) avant les démodulateurs : le décodage ne dépend plus
  de Gain RX. Au banc, AFSK faible avec impulsions : 0-16 → 20 trames sur 20.
- **Audio plat sur les fréquences APRS** : l'AGC rattrape le niveau, pas le
  rapport signal / bruit. En écoute FM la désaccentuation de l'AT1846S ôte
  ~15-20 dB à l'AFSK avant l'ADC, et avec Gain RX baissé (le DAC du
  HR_C6000 est déjà à son minimum, -31 dB, au premier cran) les paquets
  tombaient dans le bruit de la carte (8/15 : aucun décodage). Comme la v6
  (« profil RX plat » sur la bande APRS), sur 144,800, 144,390, 145,175,
  144,640, 144,660, 144,575 et 145,825 MHz (±6 kHz) avec l'APRS en fond, la
  puce passe en audio plat (désaccentuation et passe-haut voix contournés,
  passe-bas gardé), avec au moins le gain des décodeurs (**Gain dec**, comme
  le mode APRS) pour les stations lointaines, et le second démodulateur y
  désaccentue (au banc, souffle FM réaliste : AFSK plate 11 → 16 trames sur
  20, pré-accentuée 1 → 12). Les paquets sonnent plus clairs au haut-parleur
  sur ces fréquences. Profil FM normal ailleurs et en émission.
  Le spectre audio est calculé par l'affichage, hors de la boucle audio.
- À chaque trame, l'écran se rallume et une fenêtre montre l'icône du
  symbole de la station, l'indicatif, le type, le chemin, la position et le
  texte, avec un compte à rebours ; une touche la ferme, **MENU** ouvre la
  liste (le mode APRS, qui garde les trames reçues en fond). Masquée pendant
  l'émission.
- Icônes des symboles APRS (fenêtre et cartes du mode APRS), dessinées au
  trait néon (`tools/aprs_icons.py`) aux couleurs standard de chaque symbole,
  celles du jeu de référence qu'utilise aprs.fi (hessu/aprs-symbols, relevées
  par `tools/aprs_colors.py`, seules les couleurs sont reprises) : voiture et
  piéton rouges, maison et digipeater (étoile) verts, météo bleue, etc. ; les
  symboles noirs (iGate, nœud) sont en gris clair, le noir ne se verrait pas
  sur le fond. Messages et télémétrie, sans symbole : couleur de catégorie.
  Symbole à caractère superposé (overlay, ex. `S#`, `1#`, `I&`, `R&`) : le
  caractère au centre de l'étoile ou du losange comme sur aprs.fi, sinon sur
  un badge.
- **MENU → Modes → AprsFM** : ON (défaut) / OFF ; **AprsPop** : durée de la
  fenêtre, 5 à 60 s ou OFF (défaut 10 s) ; **AprsBL** : FRAME (défaut, le
  « Light on frame » de la v6) : sur 144-148 MHz le squelch n'allume plus
  l'écran, seule une trame décodée l'allume avec la fenêtre, qui reste
  éclairée tout son temps, et l'écran s'éteint ~1 s après sa fermeture
  automatique ; RX : l'ouverture du squelch allume l'écran comme ailleurs.
  Fenêtre sur OFF : comportement normal, comme la v6. La même station
  reçue de nouveau dans les 30 s (son paquet répété par un digipeater) ne
  rouvre pas la fenêtre et ne rallume pas l'écran : seul le compteur de sa
  carte augmente.

![Fenêtre APRS](docs/screenshots/19_aprs_popup.png) ![Réglages](docs/screenshots/20_menu_aprsfm.png)
![Couleurs standard : iGate, maison, voiture](docs/screenshots/24_aprs_couleurs.png)

## Modes

**F2** (touche latérale, par défaut ; voir les boutons programmables) ouvre
le lanceur, l'équivalent du F+7 de la v6 (aussi **MENU → Modes**). **HAUT/BAS** ou **1-6**, **MENU** pour ouvrir.

![Lanceur](docs/screenshots/08_lanceur_modes.png)

Un mode passe la radio en audio plat (profil AT1846S sans filtre vocal ni
désaccentuation, bande 25 kHz), coupe le PTT et laisse le haut-parleur en
écoute (le potentiomètre règle le volume, sans effet sur le décodage). Si la
fréquence est hors de la plage du mode (tableau du haut), le mode s'accorde sur
sa fréquence par défaut et la radio revient sur la fréquence et le mode
d'origine à la sortie ; une coupure de la radio pendant un mode garde aussi la
fréquence d'origine.

Écran d'un mode : fréquence, RSSI, voyant de porteuse et état du décodeur en
haut ; la carte du dernier message reçu (elle clignote à l'arrivée), les plus
anciens en dessous sur une ligne. Un message qui revient (même station APRS,
même sonde, même télécommande, même message POCSAG) met sa carte à jour et
compte les répétitions (« x3 »).

| Touche | Effet |
|---|---|
| HAUT / BAS | message précédent / suivant |
| MENU | toutes les lignes du message |
| 5 | vue niveau : rms, crête, dc, écrêtage, gain du décodeur (HAUT/BAS) |
| F2 | retour au lanceur |
| EXIT | quitte le mode |

Réglage du niveau, commun à tous les modes : volume au maximum, fréquence
sans porteuse, ajuster le gain du décodeur dans la vue niveau pour lire
« OK level » sur le souffle.

![APRS](docs/screenshots/09_aprs.png) ![POCSAG](docs/screenshots/11_pocsag.png)
![Sonde M10](docs/screenshots/12_sonde_m10.png) ![ISM](docs/screenshots/13_ism_ev1527.png)
![SSTV](docs/screenshots/14_sstv.png) ![Niveau](docs/screenshots/10_niveau.png)

- **SARSAT** (16 kHz) : écran inchangé, bandeau « SARSAT 406 », lignes en
  couleur, vue niveau sur **5**.
  ![SARSAT](docs/screenshots/sarsat_decodage.png)
- **APRS** (13,2 kHz) : une carte par station (indicatif, type, digipeater ou
  « direct », position, cap et vitesse, altitude, commentaire), demande de
  position ADRASEC signalée.
- **POCSAG** (32 kHz) : 512, 1200 et 2400 Bd en parallèle, RIC et fonction,
  texte ou numérique, mots corrigés par le BCH signalés.
- **Sonde** (48 kHz : à 32 kHz le récepteur M10 ne décode rien) : RS41
  (position, altitude) et M10/M20 (numéro de série, position, altitude,
  température, humidité, vitesses, cap, satellites, heure GPS).
- **SSTV** (30 kHz filtré puis décimé à 15 kHz, l'ADC n'ayant pas de filtre
  anti-repliement) : l'image se construit en plein écran, avec le mode et
  l'avancement ; **5** masque le bandeau.
- **ISM 433** (32 kHz) : la porteuse OOK fait taire le souffle du
  discriminateur ; le détecteur d'enveloppe d'UVLink en tire les durées
  d'impulsions, le paquet est découpé en répétitions, chacune lue en PWM
  (télécommandes) ou PPM (sondes), les répétitions votent bit à bit, les
  impulsions courtes manquées sont réinsérées sur la grille du débit. Hors
  protocole connu : « PWM n bits » / « PPM n bits » et le code hexadécimal ;
  la fiche détaillée (MENU sur la carte) ajoute de quoi identifier la sonde :
  largeur d'impulsion et intervalle de synchro, longueur de chaque répétition
  (« rows 31 31 ... », une répétition coupée en deux s'y voit), et les bits en
  binaire. Prologue reconnue en 36 ou 37 bits, comme rtl_433. **Rubicson**
  (Rubicson, TFA 30.3197, inFactory : id, canal, pile, température), vérifiée
  par son CRC-8 (0x31 / 0x6c), en 36 bits et dans une variante 32 bits reçue
  sur l'air (intervalles 2000 / 4000 µs, quartet 0xF non émis mais compté
  dans le CRC). Une répétition qui a perdu son premier bit (l'impulsion
  juste après la longue synchro, fréquent) est recalée d'un bit dans le vote ;
  si toutes l'ont perdu, le CRC dit lequel c'était.
  Seules les trames valides sont affichées : le code doit être confirmé par
  les répétitions (deux répétitions identiques, ou au moins trois avec une
  majorité des deux tiers sur chaque bit, la carte indique alors « n bit(s)
  corrected ») et passer les contrôles du protocole (code EV1527 ni tout à 0
  ni tout à 1, constante et plages Nexus, type et plages Prologue, 12 bits au
  moins). Les salves de bruit ou de parasites sont seulement comptées sur la
  ligne d'état (« ok » / « rej »). Au banc : 40 salves parasites aléatoires et
  2 min de souffle, aucune carte ; EV1527, Nexus et une EV1527 à 3 bits faux
  sur 8 répétitions décodées.
- **Balayage ISM 433** (touche **\***) : la radio parcourt la bande SRD
  433,050-434,775 MHz par pas de 25 kHz (70 canaux, environ 0,5 s par
  passage), lit le RSSI de chaque canal et s'arrête sur un canal 10 dB
  au-dessus de son bruit : le décodeur OOK tourne là jusqu'à 1,5 s de silence,
  puis le balayage reprend. Une porteuse continue sans trame valide en 6 s
  (talkie LPD, brouilleur) est sautée pendant 30 passages. Écran : spectre de
  la bande (niveau instantané et crête), canal en cours, marques magenta sur
  les canaux qui ont donné des trames valides, durée d'un passage ou canal
  d'arrêt, dernière trame. Le haut-parleur est coupé pendant le balayage et
  revient à l'arrêt sur un canal. **\*** arrête le balayage et garde comme
  fréquence du mode le canal de la dernière trame valide. Les cartes
  indiquent la fréquence où la trame a été trouvée. 868 / 869 MHz : hors de
  portée du DM-1701 et du RT3S (AT1846S limité à ~520 MHz, entrée UHF
  400-470 MHz).

## Volume et sauvegarde

- **Volume** : sur le DM-1701 le potentiomètre fournit une valeur numérique
  écrite dans le registre 0x37 du HR_C6000. Cartographié à l'oreille : niveau
  en paliers de 32 valeurs, 0xDF est le maximum utile, le bouton parcourt
  0xA1-0xDF sans recul, DAC coupé en bas de course avec hystérésis. En bas
  de course, le haut-parleur reste aussi muet (ligne de coupure) : plus de
  résidu à l'ouverture du squelch ; il revient dès que le bouton remonte.
  L'ampli, lui, suit la réception comme dans OpenRTX (l'éteindre à volume 0
  coïncidait avec la perte du décodage APRS en fond). **Premier cran plus
  doux** : le DAC est déjà à son minimum (0xA1, -31 dB) et le gain de sortie
  du HR_C6000 (0xE4 bits 7:6, 0 à +6 dB d'après OpenGD77) aussi ; en bas de
  course le gain d'entrée du HR_C6000 (0xE4 bits 5:0, entrée de l'audio reçu)
  descend donc de -3 à -12 dB par pas de 3 dB, puis le DAC prend le relais.
  Il n'agit pas sur l'entrée des décodeurs (sortie de l'AT1846S) ; -3 dB est
  remis pour l'émission (c'est aussi le gain de modulation).
  **Audio → Gain RX** (0-15) baisse toute la courbe en amont du DAC, sans
  toucher au micro ni aux décodeurs. **DAC test** et **Pot/reg** servent au
  diagnostic.
- **Micro** (**Audio → Mic**, -9 à +39 dB par pas de 3, 0 par défaut) : gain
  d'entrée du HR_C6000 en émission FM, au-dessus du niveau du firmware TYT
  (-3 dB) que garde OpenRTX ; appliqué à chaque passage en émission. Le
  limiteur de modulation du HR_C6000 borne l'excursion : monter le gain
  jusqu'à un niveau correct sur un récepteur de contrôle, sans saturation.
- **Sauvegarde** : VFO et réglages écrits en flash 3 s après le dernier
  changement et à l'extinction, usure répartie sur 644 blocs, chaque écriture
  relue, reprise sur un secteur effacé si un bloc est sale. **Service →
  SysInf** affiche « NVM save » et « Flash opt ».

## DMR (en cours) : codec AMBE+2

Le DMR demande le vocodeur AMBE+2 de DVSI, propriétaire : il **n'est pas
dans ce dépôt**. `./build.sh dmr` le recopie depuis **votre** firmware
officiel Baofeng (`DM-1701(noCSV)-V02.06.bin`, seule version reconnue, par
empreinte SHA-256) dans une zone réservée de la flash, et produit
`sarsat_dm1701_dmr_wrapped.bin` à côté du fichier officiel (hors dépôt).
Ce fichier contient du code Baofeng/DVSI : il est pour votre radio, ne le
diffusez pas. Sans codec, tout le reste du firmware fonctionne et l'écran de
test indique « ABSENT ».

```sh
./build.sh dmr "DM-1701(noCSV)-V02.06.bin"        # [dossier de sortie]
radio_tool -d 0 -f -i sarsat_dm1701_dmr_wrapped.bin
```

- **Zone codec** : 0x080A0000-0x080C3840 (secteurs 9-10), flashée comme un
  second segment de l'image TYT. Le firmware est limité à 0x080A0000
  (592 Ko, ~386 Ko utilisés) ; les réglages restent dans le secteur 11.
  Le firmware est complété par des 0xFF jusqu'au Ko suivant : le fichier TYT
  est chiffré par une clé de 1 Ko qui court sur tous les segments, alors que
  la radio déchiffre chaque bloc de 1 Ko depuis le début de la clé ; sans
  cela le second segment est écrit brouillé (constaté le 12/11/2026, « codec
  absent »). L'écran AMBE affiche le premier mot de la zone (FFFFFFFF = rien
  d'écrit, 32424D41 = en-tête présent).
- **Ce que fait `tools/dmr_codec.py`** : il prend le code du codec
  (0x080770F0-0x080867C0, 186 fonctions) et ses tables (0x080D4790-0x080E6840)
  dans l'image officielle, les déplace et corrige les 74 adresses absolues
  qu'ils contiennent, puis écrit un en-tête (points d'entrée, tailles, CRC-32)
  que le firmware vérifie avant tout appel (`protocols/DMR/ambe.c`).
- **Validé hors radio** (émulation Cortex-M4 du code officiel) : chaîne
  complète encodage → FEC (49 → 72 bits) → décodage FEC → décodage, comme le
  firmware officiel ; 598 trames identiques sans erreur ; bits émis lus par la
  méthode DSD/mbelib (ordre DMR standard) ; à 1-5 % de bits faux, seules les
  25 positions non protégées par la norme restent fausses ; codec déplacé
  identique à l'échantillon près sur 973 trames (voix, tonalités, DTMF,
  bruit, saturation, 0 et 8 % d'erreurs). RAM : 5,9 Ko encodeur, 2 Ko
  décodeur, 2 × 80 octets FEC, 3,8 Ko de pile.
- **Service → AMBE** (« perroquet ») : MENU enregistre le micro à travers
  l'encodeur (10 s max), MENU rejoue les trames décodées sur le haut-parleur.
  Rien n'est émis. ^v change le gain micro (x32 par défaut, comme le codec2
  d'OpenRTX) ; l'écran montre le niveau, le temps d'encodage et de décodage
  d'une trame (temps réel si < 20 ms) et les trames que la FEC n'a pas pu
  corriger.
- **Modes → DMR RX** (réception simplex, fonctionnelle) : le HR_C6000 fait
  la couche physique, les slots et la FEC du LC ; le firmware suit ses
  interruptions (PC0 timeslot, PC1 système), lit l'appelant et le groupe et
  passe les trames vocales (SPI2) au décodeur AMBE+2. Testé avec un AnyTone
  AT-D878UV en DMO (CC1, TS1) : 16-17 bursts vocaux par seconde (le débit
  plein), audio continu. Ce qui l'a rendu fiable, relevé dans le firmware
  officiel (émulé) :
  - mode « exact » : init, sélection de canal et commandes de slot du
    firmware officiel rejouées telles quelles (0x41 = 40/48 au repos, 50/40
    pendant un appel) ;
  - correction de fréquence du VCXO (0x47/0x48) réappliquée après chaque
    réglage du HR_C6000 ;
  - AT1846S en réception numérique comme l'officiel : 0x30 = 6026 (au lieu du
    4026 de la FM 12,5 kHz) et 0x05 = 8643 jusqu'à 455 MHz (8763 au-dessus,
    valeur laissée par OpenRTX) ; la FM retrouve 8763 ;
  - les bursts vocaux n'ont pas le drapeau « données reçues » (0x82 = 0) :
    leurs trames sont lues dans le tampon du vocodeur à chaque burst de notre
    slot (0x51 = séquence 1 à 6), la parité étant donnée par le burst A
    (synchro) ; les fausses détections du slot vide sont ignorées.

  Écran de test : ligne `t.. fec.. h.. nf.. cc..` (interruptions, trames que
  la FEC n'a pas corrigées, redémarrages du HR_C6000, bursts lus sans
  drapeau, action sur color code étranger : touche 4) ; 2 change le profil
  AT1846S, 3 envoie l'état des registres sur la trace USB, 5 lance un
  balayage, ^v le color code. Une trace texte de chaque événement sort sur le
  port série USB (0483:5740, /dev/ttyACM0) quand le câble est branché (le
  haut-parleur est alors coupé par la prise).
- **Menu → Modes → DMR ID / DMR TG / DMR CC / DMR TS / Call** : ID radio
  (saisie au clavier, ENTER valide, EXIT efface), destination (TG 9 par
  défaut), color code (1 par défaut, appliqué aussi à la réception), slot et
  type d'appel (groupe / privé). Sans ID, le PTT est refusé (« no DMR ID »).
- **Émission DMR** (PTT sur l'écran DMR RX, testée : l'AT-D878 affiche l'ID,
  le TG et restitue la voix) : séquence du firmware officiel et d'OpenGD77 :
  HR_C6000 en émission (0x40 = E3, ID source 0x14-0x16, destination
  0x61-0x63, encodage vocodeur démarré), microphone numérisé par le codec du
  HR_C6000 (I2S) et encodé en AMBE+2 par le MCU, 3 en-têtes vocaux (LC en
  page 2, 0x50 = 0x10), supertrame A..F (0x50 = 08 19 2B 3B 4A 58) avec les
  trames vocales écrites sur le SPI2, terminateur (0x50 = 0x20) au
  relâchement ; une émission tous les 60 ms (0x41 = 80 / 00 alterné).
  L'ampli est commuté burst par burst sur l'interruption RF TX du HR_C6000
  (PC2) : 0,4 ms puis 29 ms d'émission, comme l'officiel. Modulation deux
  points avec les deux amplitudes numériques de l'étalonnage (0x45 / 0x46) ;
  0x01 = 0xF0 (le bit 1, test d'équilibre I/Q, coupait toute modulation).
  AT1846S en émission comme l'officiel (0x30 = 4046, 0x40 = 0030,
  0x44 = 04FF). Sécurités : refus sans ID, arrêt si la puce ne cadence pas
  (0,3 s), coupure à 180 s. La ligne du bas montre `TX>tg b u m k`
  (destination, bursts écrits, sans trame prête, niveau micro, impulsions
  PC2).
- Rampe de puissance de l'ampli comme l'officiel : montée et descente en
  16 pas de 100 µs (tables de puissance du firmware officiel).
- Appel privé (Call = Private, DMR TG = ID du destinataire) : en-tête FLCO 3
  vérifié au récepteur SDR et reçu par l'AT-D878.
- Écran DMR : vue simple par défaut (fréquence, RSSI, appelant ou émission
  en cours, destination, CC/TS, qualité de réception ou niveau micro, propre
  ID) ; la touche 0 affiche les détails de test, seuls à réagir aux touches
  de réglage.

## Tests

`tests/decoders` nourrit les décodeurs avec un WAV, rééchantillonné au débit
du mode et converti en pas d'ADC comme la prise de la radio :

```sh
make -C tests/decoders
tests/decoders/test_dec sonde enregistrement.wav       # [décalage] [débit]
tests/decoders/test_dec sstv image.wav                 # écrit sstv_out.ppm
```

| Mode | Fichier | Résultat |
|---|---|---|
| SARSAT | balise réelle du 13/08/2026 | ID 1C72091A2B3FDFF |
| APRS | trames générées, souffle ajouté | positions et statuts |
| POCSAG | enregistrement 1200 Bd | 2 messages (SDIS, numérique) |
| Sonde | M10 réelle (Aisne, 44 s) | 42 trames sur 49, comme la référence PC |
| SSTV | fichiers de test PicoSSTV | Martin M1, Scottie DX, SC2-120, PD120 |
| ISM | EV1527, Nexus, Prologue générés, FI 60 µs | décodés, toutes répétitions d'accord |

Tous les écrans ont été vérifiés dans l'émulateur avec ces signaux.
`tools/icons.py` génère les icônes 24×24 à deux couleurs (`openrtx/include/ui/ui_icons_data.h`).

## État et limites

- **Validé sur la radio** : décodage SARSAT, sauvegarde du VFO, loi de volume.
- **Non vérifié sur l'air** : APRS (mode et écoute en fond), POCSAG, sondes,
  SSTV et ISM (validés sur PC et dans l'émulateur), DCS, nouvelle saisie et
  nouveau menu.
- ISM : le détecteur d'enveloppe a été réglé sur le souffle de l'UV-K5 ; celui
  du DM-1701 peut demander un nouvel ajustement des seuils (`ookpulse.c`).
- Balises SARSAT 2ᵉ génération (T.018) hors périmètre. Pas de GPS pour
  l'instant (prévu sur l'UART).

## Licence

GPL-3.0-or-later (OpenRTX, moteurs et écrans). Décodeur T.001 / BCH sous MIT
(moricef/Decode_sarsat_406_v1g_v2g, F4EHY), voir
`openrtx/src/protocols/SARSAT/LICENSE.moricef-upstream`. PicoSSTV sous MIT,
voir `openrtx/src/protocols/DECODERS/LICENSE.PicoSSTV-MIT`. Table DCS d'après
le firmware UV-K5 (Dual Tachyon, Apache-2.0), séquence DCS AT1846S d'après
OpenGD77 (GPL-2.0+).
Le codec AMBE+2 (DVSI, via le firmware Baofeng) n'est pas fourni : il est
copié localement depuis le firmware officiel de l'utilisateur.
