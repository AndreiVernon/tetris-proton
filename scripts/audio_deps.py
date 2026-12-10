# PlatformIO extra script: rebuild audio_data.S when a track in music/bin changes. Its .incbin
# files aren't scanned for dependencies like #include files are.
from glob import glob
from os.path import join

Import("env")

tracks = glob(join(env.subst("$PROJECT_DIR"), "music", "bin", "*.bin"))
env.Depends(join(env.subst("$BUILD_DIR"), "src", "audio_data.o"), tracks)
