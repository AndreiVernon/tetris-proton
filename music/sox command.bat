if not exist bin mkdir bin
for %%I in (*.flac) do sox "%%I" -R -G -b 8 -c 1 -e unsigned-integer -t raw "bin\%%~nI.bin" rate -v -L 44100 dither
echo Clean the PlatformIO build before building: it does not notice changed .bin files
