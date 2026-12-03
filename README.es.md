# Fūin

**Gestor de archivos rápido y pensado para el teclado, hecho con Qt 6 Quick y KIO de KDE, con vista
previa de datos y modelos de ML, paquetes de contexto para chats con IA en una tecla y un servidor MCP
para que los agentes de programación vean (y, con tu permiso, modifiquen) la carpeta que estás mirando.**

> 🇬🇧 [Read in English](README.md)

*Fūin* (封印, «sello») es la técnica de sellado de Naruto con la que se guardan cosas dentro de pergaminos:
aquí, tus ficheros.

![Vista principal](docs/screenshots/main.png)

## Funciones

- **Gestión de archivos con KIO**: pestañas, vista dividida (F3) con copiar/mover al otro panel (F5/F6),
  cuadrícula · lista · columnas, barra de ruta editable (Ctrl+L) con autocompletado (en Windows, `C:\`, otras unidades y `\\servidor\recurso` son raíces en la barra y en *Subir*; los nombres prohibidos se rechazan con un mensaje claro; las rutas largas usan la forma `\\?\`, escrita pero aún no compilada), cualquier URL de KIO
  (`sftp://` a través de libssh en cualquier compilación, `smb://`, `mtp:/`, `trash:/`…), discos con barra de uso y montar/expulsar (UDisks2 en Linux), miniaturas nativas (caché de freedesktop.org, prioridad a lo visible; vídeo y PDF con `ffmpegthumbnailer` y `evince` o `papers`),
  copiar, mover, borrar y renombrar archivos locales con un motor propio (progreso, pausa, cancelar y un diálogo de conflictos); los archivos locales van a la papelera del sistema y deshacer los devuelve; la vista de la papelera muestra la fecha de borrado y la carpeta original; `sftp://` va por libssh; las demás URL remotas siguen yendo por KIO; **deshacer** (Ctrl+Z) usa el historial propio, arrastrar y soltar, *Abrir con…*,
  filtro al escribir, búsqueda recursiva propia (sin `fd` ni `rg`: subcadena o glob; el MCP también permite coincidencia difusa y búsqueda en el contenido), insignias de git (rama y cambios).
  Las carpetas locales se actualizan solas (inotify aplica altas, bajas, cambios y renombres en la carpeta, sin recargarla; la barra lateral vigila las carpetas de sus lugares).
  *Recientes* es un historial propio (`recent.json` junto a `fuin.conf`, como máximo 200 rutas locales), combinado con los documentos recientes del sistema; *Ajustes → Lugares* puede desactivarlo o vaciarlo.
- **Vista previa**: código con resaltado, Markdown, imágenes, vídeo y PDF; **tablas** CSV/TSV/JSON/JSONL/**Parquet**
  con esquema, filas, nulos y mín/máx (en Parquet, exactos de un lector propio del pie del archivo, sin Apache Arrow; las primeras filas vienen de DuckDB, cargado solo al pedirlas; sin DuckDB el esquema se sigue viendo) más *Copiar SQL* y *Abrir en DuckDB*;
  **modelos** safetensors, GGUF y ONNX (parámetros, tipos, cuantización) sin cargar los pesos.
- **IA**:
  - **Contexto para IA** (Ctrl+Mayús+I): empaqueta la selección o la carpeta en un único Markdown o XML
    (árbol + archivos), respeta `.gitignore`, incluye **el esquema en lugar de los datos** para Parquet/CSV grandes
    y modelos, y estima los tokens. También como `fuin --context`.
  - **Servidor MCP** (`fuin --mcp`) para Claude Code, Cursor, etc.: vista actual y selección, listar, leer,
    buscar, inspeccionar datos/modelos, contexto y mostrar archivos. La escritura está **desactivada** por defecto;
    si la activas, cada cambio te pide confirmación en la ventana y se puede deshacer.
  - **Guardia de secretos**: `.env`, claves y tokens llevan una 🔑 y nunca se envían a la IA.
- **Estética**: tarjetas redondeadas, colores Material 3. Colores en vivo opcionales desde un JSON de
  [matugen](https://github.com/InioX/matugen) (transición suave al cambiar el fondo); si no, un tema oscuro integrado.

## Instalación (Arch Linux)

```sh
sudo pacman -S --needed base-devel cmake ninja extra-cmake-modules qt6-base qt6-declarative qt6-svg qt6-tools \
  kio kio-extras kcoreaddons syntax-highlighting
sudo pacman -S --needed git duckdb ffmpegthumbnailer evince kimageformats  # opcional
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$HOME/.local
cmake --build build && cmake --install build
```

> **Nota (Arch):** Fūin ya no enlaza Apache Arrow, así que no hay que recompilarlo cuando una actualización cambia el *soname* de Arrow. Instala `duckdb` si quieres las primeras filas de una vista previa de Parquet; el esquema y las estadísticas se siguen viendo sin él. La opción `FUIN_WITH_PARQUET` ya no existe.

Otras distribuciones: CMake ≥ 3.22, C++20, Qt ≥ 6.6, KDE Frameworks 6 (KIO, CoreAddons). Los discos usan UDisks2 en Linux (ya no hay dependencia directa de Solid ni de KService). Opcional: libssh ≥ 0.11 para `sftp://` (sin él la compilación sigue). La
fuente de iconos va incluida. Detalles en el [README en inglés](README.md#from-source-any-distro).

### Tests

```sh
cmake -S . -B build -DFUIN_BUILD_TESTS=ON && cmake --build build
dbus-run-session -- ctest --test-dir build --output-on-failure -LE bench
./build/tests/bench_foldermodel 1000 10000 100000   # benchmark del listado: ms por tamaño y orden
```

`FUIN_WITH_SFTP` (activada por defecto) añade `sftp://` si encuentra libssh 0.11 o posterior; `-DFUIN_WITH_SFTP=OFF` lo deja fuera.

`FUIN_WITH_KIO` (activada por defecto en Linux) usa KDE Frameworks a través de la capa de plataforma; con `-DFUIN_WITH_KIO=OFF` se sigue compilando el `fuin` de línea de comandos. En Windows también se compila `fuin-gui` (portapapeles de Qt y `ShellExecuteExW`). En Linux y macOS, sin KIO, la interfaz sigue sin construirse, porque no hay `Launcher::open`. Un job de CI **Windows (MSVC, Qt 6)** en `windows-latest` (`.github/workflows/windows.yml`) construye `fuin.exe` y `fuin-gui.exe` y publica el artefacto `fuin-windows-x64`. Las dependencias se preparan con `pwsh .github/scripts/windows-deps.ps1 deps` (detalles en [CONTRIBUTING.md](CONTRIBUTING.md)). El artefacto aún no se ha arrancado en un Windows 10/11 limpio.

`FUIN_BUILD_TESTS` está desactivada por defecto y los tests nunca se instalan. Sin bus de sesión D-Bus se omite el
test de renombrado.

## Uso

```sh
fuin ~/Dev                      # abrir
fuin --reveal ~/datos.csv       # abrir su carpeta y seleccionarlo
fuin --context . | wl-copy      # paquete de contexto al portapapeles
claude mcp add --scope user fuin -- fuin --mcp   # conectar Claude Code
```

`fuin` es un comando pequeño que solo enlaza Qt Core: responde él mismo a `--version`, `--mcp` y `--context` (unos 1,7 ms y 11 MiB en `--version`) y arranca `fuin-gui` para todo lo demás, incluido `--portal` (`execv` en Linux; `QProcess::startDetached` en Windows). En Linux, `fuin-gui` se instala en `libexec/fuin/`; en Windows, `fuin-gui.exe` es un programa de interfaz que se instala junto al `fuin.exe` de consola. Hay que instalar los dos.

En Windows, los clientes MCP deben arrancar el programa de consola `fuin.exe`, no `fuin-gui.exe`. Un job de CI ya construye ambos ejecutables; aún no hay una versión publicada, y no se han arrancado en un Windows 10/11 limpio. Claude Desktop (`%APPDATA%\Claude\claude_desktop_config.json`) y Cursor (`.cursor\mcp.json`):

```json
{ "mcpServers": { "fuin": { "command": "fuin.exe", "args": ["--mcp"] } } }
```

Si `fuin.exe` no está en el `PATH`, usa su ruta completa. El acceso del menú Inicio y las asociaciones de archivos deben apuntar a `fuin-gui.exe`. El QML se compila en el momento de construir; los ajustes, los diálogos sencillos y la vista de columnas se crean la primera vez que se abren. El objetivo de 80 ms hasta el primer fotograma aún no se cumple (unos 138–151 ms en la máquina de referencia).

### Selector de archivos del sistema (portal)

Fūin puede ser el diálogo *Abrir* / *Guardar* de otras apps a través de xdg-desktop-portal (apps Flatpak y apps
configuradas para usar el portal). La instalación añade `fuin.portal` y un servicio D-Bus que arranca
`fuin --portal` cuando hace falta; funciona tanto en `/usr` como en `~/.local` (xdg-desktop-portal 1.22 también lee
`~/.local/share/xdg-desktop-portal/portals`). Para elegirlo, en `~/.config/xdg-desktop-portal/portals.conf` (o en
`<escritorio>-portals.conf`, p. ej. `hyprland-portals.conf`, que tiene prioridad si existe), dentro de `[preferred]`:

```ini
org.freedesktop.impl.portal.FileChooser=fuin
```

y reinicia el portal con `systemctl --user restart xdg-desktop-portal`. Se desactiva con `-DFUIN_WITH_PORTAL=OFF`.
Detalles en el [README en inglés](README.md#system-file-chooser-portal).

Configuración en `~/.config/fuin/fuin.conf` (terminal, editor, archivo de colores, animaciones,
carpetas de proyectos, raíces y escritura MCP); ver el [README en inglés](README.md#configuration).

**Ajustes** (menú ⋮ o Ctrl+,) permite cambiar todas esas claves sin abrir el archivo: *General* (terminal y
editor, con lo que detecta el modo automático), *Lugares* (carpetas de proyectos y lugares adicionales),
*Apariencia* (animaciones, velocidad, archivo de colores y de ajustes del shell) y *Agentes (MCP)* (raíces y
permiso de escritura). Los cambios se guardan en `fuin.conf` y se aplican al momento. También incluye
*Aplicaciones por defecto*: la aplicación por defecto de cada tipo de archivo y todas las instaladas que lo
admiten. En Linux se escribe en `$XDG_CONFIG_HOME/mimeapps.list` (estándar XDG, que también leen GLib, xdg-utils y KDE); ya no hace falta `kbuildsycoca6`. En Windows, cambiar un predeterminado abre el diálogo *Abrir con* del sistema. Fuera de Plasma,
Fūin indica a KIO qué terminal usar para apps como vim en `~/.config/fuinrc` (nunca en `kdeglobals`).

## Hoja de ruta

Consulta [ROADMAP.md](ROADMAP.md) y el [issue fijado «Roadmap»](https://github.com/GalaStore/fuin/issues/1).

## Licencia

[MIT](LICENSE). La fuente de iconos incluida (`assets/fonts/FuinIcons.ttf`) es un subconjunto de Material Symbols
Rounded, © Google, Apache-2.0; ver [assets/fonts/LICENSE-MaterialSymbols.txt](assets/fonts/LICENSE-MaterialSymbols.txt).
