mkdir tempaudio
if not exist bin mkdir bin
for %%I in (*.flac) do ffmpeg-normalize "%%I" -o "tempaudio\%%~nI.wav" -t -16 -tp -1 -lrt 2.5
for %%I in (tempaudio\*.wav) do sox "%%I" -R -G -b 8 -c 1 -e unsigned-integer -t raw "bin\%%~nI.bin" rate -v -L 44100 dither
rmdir /s /q tempaudio
echo Clean the PlatformIO build before building: it does not notice changed .bin files
