set -eu
. ./apkenv
test ! -e userland
cp -a "$ROOT" userland
make -f finalize.mk all
