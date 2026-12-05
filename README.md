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
ambos resultados permanecen en texturas GPU. Rendimiento y Equilibrado estiman
movimiento en bloques de 16 × 16 y 8 × 8 píxeles, respectivamente. Ultra usa
tres pases jerárquicos: bloques de 16 × 16 con búsqueda ±8, refinamiento 8 × 8
con búsqueda local ±4 y refinamiento final 4 × 4 con búsqueda local ±2. Cada
bloque compara cuatro muestras de luminancia. Las pruebas nativas ejecutan los
shaders D3D11 reales con movimientos sintéticos y escenas con oclusión o
cortes. También incluyen `--video` para comparar cuadros generados con cuadros
intermedios reales de un video; la primera evaluación disponible no superó una
mezcla lineal, así que el campo actual aún no demuestra interpolación robusta.
La salida experimental registra además, en una ventana móvil de cinco
segundos, la mediana (p50), el p95 y el máximo de la desviación temporal de
`Present`, además del porcentaje de intervalos que abarcan más de un refresco.
Usa `IDXGISwapChain::GetFrameStatistics`; estas métricas complementan, no
reemplazan, el contador de llamadas `Present` por segundo, y no confirman por sí
solas qué fotogramas llegaron físicamente al panel.
En una prueba con Edge/YouTube (captura a 60 Hz, salida a 200 Hz), alinear el
planificador con el siguiente refresco estimado por QPC no mejoró de forma
consistente los resultados frente a la espera nominal: p95 4.85 frente a
4.96 ms, máximo 9.01 frente a 8.68 ms y 57.6 % frente a 57.0 % de intervalos
multirrefresco. Se retiró ese ajuste; hace falta instrumentar mejor la
presentación física antes de volver a cambiar el planificador.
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

## Estado actual y pendientes de validación

- FPSvideo sigue siendo un prototipo experimental de Windows; la generación no
  está integrada con la reproducción de archivos locales y macOS/Android no
  están implementados.
- La evaluación del clip real disponible no demuestra una mejora visual: Ultra
  obtuvo MAE 5.7596/255 frente a 4.1989/255 de una mezcla lineal simple.
- Las métricas DXGI describen llamadas y cadencia reportada por la swap chain,
  no confirman fotogramas únicos efectivamente mostrados. La prueba de
  alineamiento QPC no mejoró consistentemente el pacing y se revirtió.
- Falta verificar la presentación física con trazas apropiadas y comparar
  calidad/cadencia en las mismas escenas reales, incluyendo movimiento rápido,
  oclusiones y cambios de escena, antes de afirmar una mejora.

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
.\build\native-motion-tests\Release\motion_estimation_test.exe windows\runner\window_capture_session.cpp --video "C:\ruta\al\video-60fps.mp4"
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
real. `--benchmark` mide por separado una copia D3D11 y los shaders de diferencia y
movimiento; no incluye la captura WGC, las copias de snapshots de la cola ni la
presentación. En la RX 6800 XT, el pase de movimiento Ultra midió 5.34 ms a
1080p y 11.89 ms a 1440p; el trabajo medido de copia, diferencia y movimiento
sumó 12.13 ms a 1440p. Son pruebas sintéticas, no garantizan la cadencia real
del pipeline ni el rendimiento en otro hardware. Añade el argumento deseado al
ejecutar el programa.
`--video` decodifica hasta 180 tripletas de una fuente de 50-240 FPS mediante
Media Foundation. Compara el cuadro intermedio generado con el cuadro real
omitido y con una mezcla lineal simple; el MAE cuantifica semejanza, no sustituye
una prueba perceptual de reproducción ni valida la cadencia de presentación.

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

- **Rendimiento**: estima movimiento en bloques de 16 × 16 píxeles.
- **Equilibrado**: estima movimiento en bloques de 8 × 8 píxeles.
- **Ultra**: estima movimiento mediante refinamiento jerárquico
  16 × 16 → 8 × 8 → 4 × 4.

Ultra busca un campo de movimiento más detallado y usa una cola GPU acotada para
conservar los pares pendientes sin acumular latencia ilimitada. En la RX 6800
XT, las pruebas sintéticas a 720p dieron MAE 0.057/255 en oclusión y 0.445/255
en corte texturizado con el refinamiento Ultra; son referencias sintéticas, no
garantías de calidad visual. El pase de movimiento midió 5.34 ms a 1080p y
11.89 ms a 1440p; el benchmark excluye WGC, las copias de snapshots, generación
y presentación. La cadencia de salida ahora se sincroniza con el refresco del
monitor y el tiempo real entre capturas; el swap chain limita a un frame la
latencia pendiente. Ultra todavía puede reducir la cadencia en equipos que no
completen el pipeline a tiempo. La salida puede contener artefactos, en especial
con oclusiones, movimiento rápido o cambios de escena. Para reducir el
ghosting, el shader compara las muestras compensadas y, ante desacuerdos fuertes,
prefiere el frame fuente temporalmente más cercano en lugar de mezclar ambos;
esto puede reducir la interpolación local y aún requiere validación visual real.
La tarjeta **FPS DE SALIDA** expresa llamadas `Present` exitosas por segundo;
no confirma que sean fotogramas únicos mostrados en el monitor ni demuestra
por sí sola la calidad percibida. Durante la generación, la interfaz también
muestra la frecuencia detectada del monitor de salida y cuántos pares de frames
se descartaron para evitar acumular retraso.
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
