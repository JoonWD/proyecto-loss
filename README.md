# FPSvideo

Aplicación experimental para explorar el escalado y procesamiento de video. En
esta etapa permite seleccionar un video local y consultar su duración,
resolución y FPS cuando el sistema puede leer esos metadatos. Todavía no procesa
los archivos locales. La captura de ventanas incluye un modo experimental de
generación de cuadros intermedios.
Si el sistema no proporciona todos los datos, FPSvideo usa FFprobe como
alternativa.
La lectura completa de algunos archivos MKV sigue pendiente; en la prueba
actual no se obtuvieron resolución ni FPS.

La fase actual permite seleccionar una ventana de Windows y capturar sus
fotogramas con Windows Graphics Capture y Direct3D 11. La aplicación muestra la
resolución y una tendencia de los FPS capturados durante los últimos 30 segundos.
La medición usa las marcas de tiempo del compositor de Windows; puede diferir
del contador interno de FPS que muestra un juego. Los fotogramas permanecen en
GPU mediante dos buffers D3D11 consecutivos, independientes de la vista previa
de Flutter y sin lectura de píxeles a la CPU. Los shaders de cómputo calculan
la diferencia por píxel y una estimación inicial de movimiento por bloques;
ambos resultados permanecen en texturas GPU. Los perfiles estiman movimiento
en bloques de 16 × 16, 8 × 8 y 4 × 4 píxeles, respectivamente, con cuatro
muestras de luminancia y búsqueda entera hasta ±8 píxeles. Las pruebas nativas
ejecutan los shaders D3D11 reales con movimientos sintéticos y escenas con
oclusión o cortes; todavía falta validar imágenes reales y el campo no
constituye por sí solo un método de interpolación robusto.
En sistemas compatibles, el cursor del sistema se excluye; los cambios visuales
de la aplicación provocados por el mouse (como controles o efectos al pasar por
encima) sí cuentan como fotogramas. La generación de cuadros intermedios sigue
siendo experimental. La captura requiere Windows 10 versión 1903 o posterior y
depende de que Windows permita capturar el contenido de la ventana.

El monitor asociado, su resolución y frecuencia de refresco se muestran para
informar las decisiones futuras de salida. La captura elige el adaptador gráfico
del monitor donde está la ventana al iniciar; la adaptación efectiva de la
salida todavía está pendiente. Los datos del monitor se consultan al seleccionar
la ventana; vuelve a seleccionarla si la mueves a otra pantalla.

## Desarrollo en Windows

Requisitos:

- Flutter SDK en el canal estable.
- Git para Windows.
- Visual Studio Build Tools 2022 con la carga de trabajo **Desarrollo para el
  escritorio con C++**.

Desde la carpeta del proyecto:

```powershell
flutter doctor
flutter pub get
flutter run -d windows
```

Para validar cambios y generar una versión de prueba:

```powershell
flutter analyze
flutter test
flutter build windows --release
```

Para ejecutar las pruebas del shader de movimiento en una GPU D3D11:

```powershell
cmake -S windows\tests -B build\native-motion-tests -G "Visual Studio 17 2022" -A x64
cmake --build build\native-motion-tests --config Release
.\build\native-motion-tests\Release\motion_estimation_test.exe windows\runner\window_capture_session.cpp
.\build\native-motion-tests\Release\motion_estimation_test.exe windows\runner\window_capture_session.cpp --quality
```

La prueba copia su campo de salida a CPU únicamente para verificar los
resultados. `--quality` ejecuta también el shader de generación usado por la
aplicación. Compara el intermedio de una traslación conocida con su cuadro medio
de referencia a 720p y 1080p, y mide el error absoluto medio (MAE) de un objeto
móvil con oclusión a 720p. También prueba cortes uniformes y texturizados,
verificando que el resultado use la fuente más cercana en lugar de mezclar ambas.
La salida informa el MAE y el coste GPU del shader de generación; en la RX 6800
XT, el coste medido fue 0.10 ms a 720p y 0.20 ms a 1080p, sin ser garantía para
otro hardware. Los umbrales de MAE son 1/255 en estas escenas sintéticas; excluye
bordes sin correspondencia. Estas pruebas no sustituyen la evaluación con video
real. `--benchmark` mide por separado una copia D3D11 y ambos shaders de cómputo;
no incluye la captura WGC ni la presentación. Añade el argumento deseado al
ejecutar el programa.

Durante una captura real, la aplicación también muestra la última medición de
GPU de `CopyResource` y de los pases de diferencia y movimiento. Usa marcas de
tiempo D3D11 sin espera activa ni lectura de píxeles a CPU; las consultas que
aún no están listas se recogen en un fotograma posterior. Son tiempos de GPU
del trabajo enviado por la captura, no el tiempo de CPU ni el coste de presentar
una imagen. También se muestra el tiempo de CPU por callback de WGC. La
presentación se ejecuta en un worker separado, fuera del callback de captura;
el tiempo de CPU de preparación de salida mide el envío de comandos de dibujo,
no la ejecución GPU ni la espera de `Present(1, 0)`. Compáralos con el benchmark
sintético con cautela y no los interpretes como latencia completa de extremo a
extremo.

## Generación experimental de fotogramas

En Windows, inicia la captura de una ventana y selecciona **Probar generación**
para abrir una ventana D3D11 independiente. El callback de captura publica la
versión del frame y un worker separado copia snapshots de GPU, dibuja el frame
fuente y el intermedio sintetizado, y llama a `Present(1, 0)` fuera del mutex de
captura. En una prueba visual con YouTube en Edge, a 1366 × 768 y con el monitor
informado a 60 Hz, se observó imagen cambiante: 29.79 FPS capturados y 61.59
llamadas `Present` exitosas por segundo. Las últimas muestras GPU fueron
0.03 ms (copia), 0.04 ms (diferencia) y 1.11 ms (movimiento); la última muestra
de CPU de preparación de salida fue 0.14 ms. Son lecturas de una sesión, no
promedios ni garantía de rendimiento en otros equipos.

Elige uno de los perfiles antes de iniciar la generación:

- **Rendimiento**: genera un intermedio (x2) y estima movimiento en bloques de
  16 × 16 píxeles.
- **Equilibrado**: genera un intermedio (x2) y estima movimiento en bloques de
  8 × 8 píxeles.
- **Ultra**: genera dos intermedios (x3) y estima movimiento en bloques de
  4 × 4 píxeles.

Los tres perfiles usan cuatro muestras SAD por bloque y buscan desplazamientos
enteros hasta ±8 píxeles. Los bloques más pequeños pueden describir movimiento
local con más detalle, pero no garantizan mejor calidad. En la RX 6800 XT, las
pruebas sintéticas a 720p dieron MAE 0.055/255 en oclusión y 0.163/255 en corte
texturizado con bloques 4 × 4, frente a 0.057/255 y 0.193/255 con 8 × 8. Son
referencias sintéticas, no garantías de calidad visual. El benchmark del shader
de movimiento midió 13.22 ms a 1080p con bloques 4 × 4 (frente a 7.22 ms con
8 × 8); excluye WGC, generación y presentación, así que el perfil puede reducir
la cadencia real incluso en hardware potente. Ultra intenta presentar tres
cuadros por cada intervalo entre fuentes, sin limitar el multiplicador a la
frecuencia informada del monitor. La salida puede contener artefactos, en
especial con oclusiones, movimiento rápido o cambios de escena. La métrica
**Llamadas Present / s** cuenta llamadas `Present` exitosas; no mide refrescos
únicos confirmados en el monitor ni demuestra por sí sola la calidad percibida.
Este prototipo no integra FSR ni DLSS y todavía no es una solución de uso
general.
El visor conserva la relación de aspecto de la fuente al redimensionarlo o
moverlo entre monitores; si sobra espacio, centra la imagen sobre bandas negras
en vez de estirarla o recortarla. **Pantalla completa** abre el visor sin bordes
en el monitor donde está la ventana. **Volver** cierra el visor y regresa al
panel sin detener la captura; **Esc** sale de pantalla completa y restaura la
ventana. Un control compacto en la esquina inferior derecha alterna entre
pantalla completa y ventana; **Volver** aparece por separado en la esquina
superior izquierda al maximizar o entrar en pantalla completa.

## Otras plataformas

El proyecto tiene carpetas iniciales para macOS y Android. Para compilar para
macOS se necesita macOS con Xcode; para Android se necesita Android Studio y el
Android SDK. Por ahora el entorno está preparado y verificado para Windows.

La primera compilación de Windows descarga las bibliotecas precompiladas de
FFmpeg. El paquete FFmpegKit Minimal está bajo LGPL-3.0. Al distribuir la
aplicación, conserva junto al ejecutable la carpeta
`licenses/ffmpeg_kit_flutter_new_min/` generada por el paquete, que contiene los
avisos de licencia de FFmpeg y sus bibliotecas.
