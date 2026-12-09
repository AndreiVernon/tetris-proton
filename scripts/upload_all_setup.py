# PlatformIO extra script: make Upload flash every connected Proton at once (see upload_all.py)
from os.path import join

Import("env")

runner = join(env.subst("$PROJECT_DIR"), "scripts", "upload_all.py")
env.Replace(UPLOADCMD='"$PYTHONEXE" "%s" $UPLOADER $UPLOADERFLAGS' % runner)
