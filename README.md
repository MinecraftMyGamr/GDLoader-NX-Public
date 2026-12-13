# GDLoader-NX

Cargador homebrew para **Nintendo Switch** que ejecuta la versión **Android ARM64 de Geometry Dash** de forma
nativa, usando **tus propios archivos del juego**. Incluye soporte para **Geode** y sus mods, juego en línea,
sonido, guardado por perfil de usuario, control con mandos, cursor y teclado de la Switch.

> ⚠️ **Lee el [aviso de responsabilidad](DISCLAIMER.md).** Ni Anthropic ni MinecraftMyGamr se hacen responsables
> por ningún daño material, digital o de otra categoría en tu consola. Úsalo bajo tu propio riesgo.

> 🚫 **Este repositorio no incluye archivos del juego.** Las librerías (`.so`), el APK y los recursos tienes que
> sacarlos **tú mismo de tu propia copia legal** de Geometry Dash para Android. No pidas ni compartas esos archivos.

---

## Requisitos

- Nintendo Switch con **firmware personalizado** (Atmosphère) y **hbmenu**.
- Tu copia legal de **Geometry Dash para Android**, versión **2.2091** (versionCode 43).
  Otras versiones pueden arrancar, pero Geode solo se carga con la 2.2091.
- Conexión a internet (opcional) para niveles en línea, cuentas y mods en línea.

## Archivos necesarios

Todo va en **una sola carpeta**. La ruta recomendada es **`sd:/switch/gdash/`** (el forwarder solo abre esa ruta).

| Archivo | ¿Obligatorio? | De dónde sale |
|---|---|---|
| `gdloader.nro` | Sí | [Releases](../../releases) de este repo, o compílalo tú |
| `libcocos2dcpp.so` | Sí | Tu APK: carpeta `lib/arm64-v8a/` |
| `libfmod.so` | Sí | Tu APK: carpeta `lib/arm64-v8a/` |
| Tu APK de Geometry Dash (`*.apk`) | Sí | Tu copia del juego. Cualquier nombre que termine en `.apk`; se leen los recursos de él |
| `cacert.pem` | Para jugar en línea | Paquete de certificados de [curl.se/ca/cacert.pem](https://curl.se/ca/cacert.pem) |
| `Geode.android64.so` | Solo para Geode | Release oficial de Geode para Android ([geode-sdk.org](https://geode-sdk.org)) |
| `libc++_shared.so` | Solo para Geode | El que acompaña a Geode para Android (arm64-v8a) |
| `geode-internal/game_version.txt` | Solo para Geode | Créalo tú: un archivo de texto que contenga solo `43` |

Estructura recomendada:

```
sd:/switch/gdash/
├── gdloader.nro
├── libcocos2dcpp.so
├── libfmod.so
├── GeometryDash.apk          (nombre libre, debe terminar en .apk)
├── cacert.pem                (opcional, para jugar en línea)
├── Geode.android64.so        (opcional, Geode)
├── libc++_shared.so          (opcional, Geode)
└── geode-internal/
    └── game_version.txt      (opcional, Geode: contiene "43")
```

El cargador crea solo estas carpetas y archivos:

| Ruta | Para qué |
|---|---|
| `save/` | Guardado del juego (el del primer perfil que abra el juego) |
| `profiles/<id>/` | Guardado y ajustes independientes de cada perfil de usuario |
| `game/geode/mods/` | Aquí van los mods `.geode` |
| `geode-internal/` | Datos internos de Geode |
| `prefs.txt` | Ajustes del juego |
| `log.txt` | Registro de cada sesión; si algo falla, aquí dice dónde |

## Instalación

1. Crea la carpeta `sd:/switch/gdash/`.
2. Abre tu APK de Geometry Dash como si fuera un `.zip` y copia `lib/arm64-v8a/libcocos2dcpp.so` y
   `lib/arm64-v8a/libfmod.so` a la carpeta.
3. Copia también el APK completo a la carpeta.
4. Descarga `gdloader.nro` de [Releases](../../releases) y cópialo a la carpeta.
5. (Opcional) Copia `cacert.pem` para jugar en línea.
6. (Opcional, Geode) Copia `Geode.android64.so`, `libc++_shared.so` y crea `geode-internal/game_version.txt`
   con el contenido `43`. Los mods `.geode` van en `game/geode/mods/`.

## Cómo abrirlo

- **Modo title takeover (recomendado sin forwarder):** abre cualquier juego **manteniendo R** para entrar a hbmenu
  con toda la memoria, y lanza GDLoader-NX. En modo applet (desde el álbum) no hay memoria suficiente y el
  cargador te avisará.
- **Forwarder NSP:** un ícono en el menú HOME que abre `sdmc:/switch/gdash/gdloader.nro`. Al actualizar el `.nro`
  no hace falta reinstalarlo. Ver [Forwarder](#forwarder-nsp).

Al arrancar:
- Elige tu **perfil**: cada perfil tiene su propio guardado.
- Mantén **−** justo después de elegir el perfil para abrir Geode en **modo seguro** (todos los mods apagados).
- Mantén **L** al arrancar para abrir el juego **sin Geode**.

## Controles

**Modo portátil (Joy-Con puestos):** pantalla táctil, **A / ZR / R** = saltar, **B** = atrás en menús,
**+** = pausa/atrás, cruceta y stick = moverse en plataforma (el stick no salta al empujarlo hacia arriba; moverse en plataforma necesita el mod Switch Optimizer).

**En dock o con los Joy-Con fuera:** el **stick izquierdo mueve un cursor** en los menús, **A** = clic,
**B** = atrás, **stick derecho** = desplazar listas (solo arriba/abajo). Dentro de un nivel el cursor solo aparece
en la pausa y en la pantalla final. Si tocas la pantalla, el cursor se esconde y manda la pantalla táctil.
Con los Joy-Con fuera pero apagados, solo se usa la pantalla táctil.

**Un solo Joy-Con (acostado):** si solo hay un Joy-Con fuera y encendido, ese es el jugador 1 en todo el juego.

**Niveles de 2 jugadores:** se abre el menú de la Switch para elegir **un Joy-Con acostado por jugador**
(ni el par completo ni el Pro Controller). Si lo cierras sin conectarlos, vuelve a aparecer; si lo cierras otra vez,
sales del nivel. Sin mandos encendidos en modo portátil, se juega con la pantalla táctil. Al salir del nivel los
Joy-Con vuelven a ser un solo mando.

| Joy-Con acostado | Saltar / clic | Atrás | Pausa |
|---|---|---|---|
| R | X | A | + |
| L | flecha abajo | flecha izquierda | − |

**Teclado:** al tocar un cuadro de texto (comentarios, buscadores, mods de Geode) se abre el teclado de la Switch.

**Salir:** botón Salir de Geometry Dash, mantener **+ y −**, o cerrar desde HOME. El juego guarda antes de cerrar.

## Mod Switch Optimizer (opcional)

En `mods/switch-optimizer/` hay un mod de Geode hecho para la Switch:
- Mantiene en memoria las texturas de nivel que más se reutilizan.
- Permite limitar las partículas.
- Le avisa al cargador qué pasa en el nivel (pausa, 2 jugadores), necesario para el cursor en la pausa y el
  modo de 2 jugadores.
- Mueve al jugador con el mando dentro de los niveles. **Sin este mod, en los niveles de plataforma el mando solo
  puede saltar:** la versión de Android no tiene controles de plataforma por teclado y cualquier tecla salta.
- Vibración del mando (HD rumble) por evento: muerte, nivel completado, cualquier efecto de sonido y los 74 eventos
  del trigger Event (saltos, aterrizajes, orbes, pads, portales…). Todo viene **apagado**; cada evento tiene su
  casilla y su intensidad propia. Se configura en los ajustes del mod o con el botón **Vibracion** del menú de pausa.

Descarga el `.geode` de [Releases](../../releases) y cópialo a `sd:/switch/gdash/game/geode/mods/`.

## Forwarder NSP

El workflow **Forwarder NSP parts** compila las piezas del forwarder (nx-hbloader apuntando a
`sdmc:/switch/gdash/gdloader.nro`, NPDM, NACP y `hacbrewpack.exe` para Windows), **sin llaves**.
El NSP lo empaquetas **tú en tu PC con tus propias llaves** (`prod.keys` sacadas de tu consola):

```
hacbrewpack.exe -k prod.keys --titleid 0100f1a5d0c40000 --titlename "Geometry Dash" --titlepublisher "GDLoader-NX" ^
  --exefsdir forwarder-parts/exefs --controldir forwarder-parts/control --noromfs --nologo --nspdir nspout
```

Si quieres portada, pon tu propia imagen JPEG de 256×256 en `nsp/icon.jpg` antes de ejecutar el workflow.
**Nunca subas ni compartas tus `prod.keys`.** Instala el NSP con DBI o Goldleaf.

## Compilar

Con [devkitPro](https://devkitpro.org) (devkitA64 + libnx + switch-mesa):

```
make
```

O usa los workflows de GitHub Actions incluidos: **Compilar GDLoader-NX** (`.nro`) y
**Switch Optimizer mod** (`.geode`).

## Créditos

- [Geode](https://geode-sdk.org): cargador de mods de Geometry Dash.
- [devkitPro / libnx](https://github.com/switchbrew/libnx), [nx-hbloader](https://github.com/switchbrew/nx-hbloader),
  [hacBrewPack](https://github.com/rlaphoenix/hacBrewPack).
- Geometry Dash es de RobTop Games. Este proyecto no está afiliado a RobTop Games, Nintendo, Geode ni Anthropic.

## Licencia

[MIT](LICENSE). Lee también el [aviso de responsabilidad](DISCLAIMER.md).
