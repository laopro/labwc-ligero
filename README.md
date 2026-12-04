# labwc-ligero

Escritorio estilo Windows sobre **labwc** (Wayland) pensado para computadoras con pocos recursos.
En reposo usa unos **160 MB** en total (compositor + barra + notificaciones), sin procesos que despierten
el procesador. Todo lo demas (menus, paneles, capturas) solo existe mientras esta abierto.

## Instalar

```sh
git clone https://github.com/laopro/labwc-ligero
sh labwc-ligero/install.sh          # pregunta antes de tocar el sistema
```

Despues cierra sesion y elige **labwc**. Si no hay pantalla de inicio de sesion, el instalador ofrece
arrancarlo al entrar en tty1. La carpeta clonada se puede borrar despues.

## Actualizar

```sh
labwc-ligero update     # baja lo nuevo y lo aplica al momento; tus ajustes, fondo y teclado se quedan
labwc-ligero check      # solo dice si hay algo nuevo
labwc-ligero version
```

Tambien en **Settings > About > Check for updates**.

**Que se conserva al actualizar:** tus ajustes de Settings (`settings.ini`, no se incluye en el paquete),
el teclado y variables de `environment`, fondo, apps predeterminadas, GTK, pantallas (`monitors`) y
cualquier archivo que hayas cambiado a mano. Un archivo solo se reemplaza si cambio en el paquete y no lo
editaste; si lo editaste, la version nueva queda al lado como `NOMBRE.labwc-new` para que compares.
Solo se instalan los paquetes que faltan (no se actualiza el resto del sistema), solo se recompila si cambio
el codigo en C, y la barra se reinicia solo si cambio. Antes de cada actualizacion se guarda un respaldo en
`~/.config/labwc-ligero-respaldo-FECHA` (se conservan los 3 ultimos).

Si tienes la version vieja del `.run`, instala una vez con `git clone` como arriba (tus ajustes se respaldan)
y desde ahi ya solo `labwc-ligero update`.

## Sin internet / un solo archivo

`./make-bundle.sh` crea `dist/labwc-ligero.run`; en la otra compu: `sh labwc-ligero.run` (`--yes` sin preguntas).

## Publicar cambios (solo el autor)

`./publish.sh "que cambio"` copia el escritorio actual a esta carpeta, hace commit y lo sube a GitHub.

**Distros:** Arch y derivadas (CachyOS, EndeavourOS, Manjaro) completas. Fedora 41+ y
Debian 13 / Ubuntu 25.04+ deberian funcionar; si falta algun paquete el instalador lo avisa y sigue.
Distros viejas (Debian 12, Ubuntu 22.04/24.04) traen labwc/fuzzel demasiado viejos.

Tu configuracion anterior se copia a `~/.config/labwc-ligero-respaldo-FECHA`. Para quitarlo: `./uninstall.sh`.

## Que incluye

| | |
|---|---|
| Barra | Inicio, ventanas abiertas con menu de clic derecho, bandeja, unidades USB, wifi, bluetooth, volumen, teclado, bateria, reloj, apagar, notificaciones, mostrar escritorio |
| Paneles | Wi-Fi, Bluetooth, sonido (salida/entrada), bateria + brillo + perfil, notificaciones: dentro de la barra, en C, sin abrir programas |
| Menus | Inicio con buscador (las apps mas usadas primero), energia y Win+V con miniaturas: tambien dentro de la barra (fuzzel queda de respaldo) |
| Alt+Tab | Cuadros horizontales con vista de la ventana, icono y nombre de la app |
| Escritorio | Fondo (imagen o color), clic derecho: terminal, administrador de tareas, cambiar fondo |
| Discos | Montaje automatico de USB y particiones; Windows con inicio rapido se abre en solo lectura |
| Portapapeles | Historial tipo Win+V con imagenes, anclar, pegado automatico |
| Captura | Win+Shift+S (area) e Impr Pant (pantalla), al portapapeles y a Pictures/Screenshots |
| Otros | Indicador de volumen/brillo, bloqueo a los 10 min, suspension a los 30, grabar pantalla (OBS) |

## Atajos

| Tecla | Accion |
|---|---|
| Win | Menu Inicio |
| Win+E / Win+T | Archivos / Terminal |
| Win+V | Historial del portapapeles (Supr borra, Ctrl+P ancla; se conserva al reiniciar) |
| Win+Shift+S | Captura de area |
| Win+L | Bloquear |
| Win+D | Mostrar escritorio |
| Win+flechas | Acomodar ventanas (mitades y esquinas) |
| Win+Espacio | Cambiar distribucion de teclado (si hay mas de una) |
| Ctrl+Shift+Esc | Administrador de tareas |

## Ajustes

Menu Inicio > **Settings** (o clic derecho en el escritorio): color, fondo, iconos, cursor, resolucion y escala de cada pantalla (con vuelta atras automatica a los 15 s, como Windows), tamano del texto del menu, barra (arriba/abajo, alto, reloj, botones), teclado y touchpad, bloqueo/suspension, avisos, portapapeles y apps predeterminadas. Se guarda en `~/.config/labwc/settings.ini`; no gasta nada cuando esta cerrado.

## Archivos

- `~/.config/labwc/` atajos (`rc.xml`), menu del escritorio, scripts y partes en C (`src/`, se recompilan con `make -C ~/.config/labwc/src`)
- `~/.config/labwc/bin/labwc-shell` barra, ventanas, bandeja, avisos, fondo, automontaje, bloqueo e historial del portapapeles (un solo programa, ~5 MB)
- `~/.config/labwc/wallpaper` ruta de la imagen o color `#rrggbb`

## Si algo falla

- **Pantalla negra al entrar** (graficas muy viejas): instala con `--pixman` o agrega `WLR_RENDERER=pixman` a `~/.config/labwc/environment`.
- **La barra no aparece tras actualizar el sistema:** `make -B -C ~/.config/labwc/src` y vuelve a entrar.
