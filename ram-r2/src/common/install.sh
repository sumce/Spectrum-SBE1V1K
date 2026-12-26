set -e
. ./apkenv
python3 getpkgs.py
api add --no-scripts $(cat request)
api query --fields name,version --format json --installed '*' >installed.json
