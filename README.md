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
ambos resultados permanecen en texturas GPU. La estimación compara bloques de
16 × 16 píxeles con cuatro muestras de luminancia y búsqueda entera completa
hasta ±8 píxeles. Una prueba nativa ejecuta el mismo shader en D3D11 y valida
desplazamientos sintéticos y escenas estáticas; todavía falta validar imágenes
reales y el campo no constituye por sí solo un método de interpolación robusto.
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
```

La prueba copia su campo de salida a CPU únicamente para verificar los
resultados. `--benchmark` mide por separado una copia D3D11 y ambos shaders
sobre texturas sintéticas; no incluye la captura WGC ni el coste de presentar
una salida. Añade ese argumento al ejecutar el programa.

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

La estimación SAD usa cuatro muestras por bloque de 16 × 16 y busca
desplazamientos hasta ±8 píxeles. La salida puede contener artefactos, en
especial con oclusiones, movimiento rápido o cambios de escena. La métrica
**Llamadas Present / s** cuenta llamadas `Present` exitosas; no mide refrescos
únicos confirmados en el monitor ni demuestra por sí sola la calidad percibida.
Este prototipo no integra FSR ni DLSS y todavía no es una solución de uso
general.
Al maximizar la ventana de salida aparece **Volver**; el botón cierra esa vista
y retorna al panel de FPSvideo mientras la captura sigue activa.

## Otras plataformas

El proyecto tiene carpetas iniciales para macOS y Android. Para compilar para
macOS se necesita macOS con Xcode; para Android se necesita Android Studio y el
Android SDK. Por ahora el entorno está preparado y verificado para Windows.

La primera compilación de Windows descarga las bibliotecas precompiladas de
FFmpeg. El paquete FFmpegKit Minimal está bajo LGPL-3.0. Al distribuir la
aplicación, conserva junto al ejecutable la carpeta
`licenses/ffmpeg_kit_flutter_new_min/` generada por el paquete, que contiene los
avisos de licencia de FFmpeg y sus bibliotecas.
