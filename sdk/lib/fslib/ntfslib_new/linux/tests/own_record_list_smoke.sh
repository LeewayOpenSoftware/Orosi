#!/bin/sh
# An attribute list that names only the record it is in is no error: the check reports nothing and a repair changes
# nothing. With name offset 0 in its entries it is one, and the repair removes the list.
set -eu

driver=$1
mkntfs=$2

workdir=$(mktemp -d "${TMPDIR:-/tmp}/ntfslib-ownlist.XXXXXX")
trap 'rm -rf "$workdir"' EXIT HUP INT TERM
base="$workdir/base.ntfs"
image="$workdir/volume.ntfs"
: >"$workdir/check.txt"

fail()
{
    echo "$1" >&2
    cat "$workdir/check.txt" >&2
    exit 1
}

# tool.py <image> <name offset> <name>[:out|:<file>]...: gives each file such a list, with :out in a cluster of its own,
# with :<file> in the first cluster of that file
cat >"$workdir/tool.py" <<'PY'
import struct
import sys

with open(sys.argv[1], 'rb') as f:
    img = bytearray(f.read())
cluster = img[13] * 512
mft = struct.unpack_from('<Q', img, 0x30)[0] * cluster


def load(number):
    r = bytearray(img[mft + number * 1024:mft + number * 1024 + 1024])
    usa = struct.unpack_from('<H', r, 4)[0]
    for i in (1, 2):
        r[i * 512 - 2:i * 512] = r[usa + 2 * i:usa + 2 * i + 2]
    return r


def attributes(r):
    p = struct.unpack_from('<H', r, 20)[0]
    while struct.unpack_from('<I', r, p)[0] != 0xffffffff:
        kind, length = struct.unpack_from('<II', r, p)
        yield p, kind, length
        p += length


def free_cluster():
    r = load(6)
    p = next(p for p, kind, length in attributes(r) if kind == 0x80)
    q = p + struct.unpack_from('<H', r, p + 32)[0]
    first = q + 1 + (r[q] & 15)
    bitmap = int.from_bytes(r[first:first + (r[q] >> 4)], 'little', signed=True) * cluster
    n = 4000
    while img[bitmap + n // 8] >> n % 8 & 1:
        n += 1
    img[bitmap + n // 8] |= 1 << n % 8
    return n


def find(wanted):
    for number in range(24, 200):
        if img[mft + number * 1024:mft + number * 1024 + 4] == b'FILE':
            r = load(number)
            for p, kind, length in attributes(r):
                if kind == 0x30 and r[p + 90:p + 90 + 2 * r[p + 88]].decode('utf-16-le') == wanted:
                    return number, r
    sys.exit('no ' + wanted)


def first_cluster(wanted):
    r = find(wanted)[1]
    p = next(p for p, kind, length in attributes(r) if kind == 0x80)
    q = p + struct.unpack_from('<H', r, p + 32)[0]
    first = q + 1 + (r[q] & 15)
    return int.from_bytes(r[first:first + (r[q] >> 4)], 'little', signed=True)


def add_list(wanted, outside):
    number, r = find(wanted)
    reference = struct.unpack_from('<H', r, 16)[0] << 48 | number
    data = b''
    for p, kind, length in attributes(r):
        at, size = p + struct.unpack_from('<H', r, p + 10)[0], 2 * r[p + 9]
        name = bytes(r[at:at + size])
        size = (26 + size + 7) & ~7
        data += (struct.pack('<IHBBQQH', kind, size, r[p + 9], 26 if name else int(sys.argv[2]), 0, reference,
                             struct.unpack_from('<H', r, p + 14)[0]) + name).ljust(size, b'\0')
    instance = struct.unpack_from('<H', r, 40)[0]
    struct.pack_into('<H', r, 40, instance + 1)
    if outside:
        lcn = free_cluster() if outside == 'out' else first_cluster(outside)
        img[lcn * cluster:(lcn + 1) * cluster] = data.ljust(cluster, b'\0')
        a = struct.pack('<IIBBHHHQQHHIQQQ', 0x20, 72, 1, 0, 64, 0, instance, 0, 0, 64, 0, 0, cluster, len(data), len(data))
        a += (b'\x21\x01' + struct.pack('<H', lcn)).ljust(8, b'\0')
    else:
        a = struct.pack('<IIBBHHHIHBB', 0x20, 24 + len(data), 0, 0, 24, 0, instance, len(data), 24, 0, 0) + data
    p = next(p + length for p, kind, length in attributes(r) if kind == 0x10)
    used = struct.unpack_from('<I', r, 24)[0]
    if used + len(a) > 1000:
        sys.exit('no room in ' + wanted)
    r[p:] = (a + r[p:used]).ljust(1024 - p, b'\0')
    struct.pack_into('<I', r, 24, used + len(a))
    usa = struct.unpack_from('<H', r, 4)[0]
    for i in (1, 2):
        r[usa + 2 * i:usa + 2 * i + 2] = r[i * 512 - 2:i * 512]
        r[i * 512 - 2:i * 512] = r[usa:usa + 2]
    img[mft + number * 1024:mft + number * 1024 + 1024] = r


for item in sys.argv[3:]:
    add_list(*(item + ':').split(':')[:2])
with open(sys.argv[1], 'wb') as f:
    f.write(img)
PY

contents()
{
    for folder in / /dir0 /dir1; do
        "$driver" --list "$image" "$folder" || fail "cannot list $folder"
    done
    for file in big0.bin small0.bin small1.bin empty0.bin; do
        "$driver" --cat "$image" "/$file" || fail "cannot read $file"
    done
}

same()
{
    contents >"$workdir/now.txt"
    cmp -s "$workdir/contents.txt" "$workdir/now.txt" || fail "$1: other names or contents"
}

silent()
{
    "$driver" --check "$image" "$@" >"$workdir/check.txt" || fail "errors"
    if grep -q '^event ' "$workdir/check.txt"; then fail "something is reported"; fi
}

truncate -s 32M "$base"
"$mkntfs" -F -Q -q -L OWNLIST "$base" 2>/dev/null
head -c 20000 /dev/urandom >"$workdir/big"
echo text >"$workdir/small"
for file in big0.bin small0.bin small1.bin empty0.bin; do
    "$driver" --create-file "$base" "/$file" >/dev/null
done
"$driver" --write "$base" /big0.bin 0 "$workdir/big" >/dev/null
"$driver" --write "$base" /small0.bin 0 "$workdir/small" >/dev/null
"$driver" --write "$base" /small1.bin 0 "$workdir/small" >/dev/null
for folder in dir0 dir1; do
    "$driver" --create-dir "$base" "/$folder" >/dev/null
    "$driver" --create-file "$base" "/$folder/child.txt" >/dev/null
done
cp "$base" "$image"
silent
contents >"$workdir/contents.txt"
lists='small0.bin small1.bin:out dir0 dir1:out empty0.bin big0.bin:out'

# shellcheck disable=SC2086
python3 -I "$workdir/tool.py" "$image" 26 $lists
cp "$image" "$workdir/lists.ntfs"
same "with lists"
silent
silent --fix
cmp -s "$image" "$workdir/lists.ntfs" || fail "a repair changed the volume"

# Files with such a list can be changed and deleted
"$driver" --write "$image" /small1.bin 0 "$workdir/big" >/dev/null
"$driver" --cat "$image" /small1.bin | cmp -s "$workdir/big" - || fail "small1.bin has other data"
"$driver" --create-file "$image" /dir1/new.txt >/dev/null
"$driver" --remove "$image" /big0.bin >/dev/null
"$driver" --remove "$image" /small0.bin >/dev/null
silent

cp "$base" "$image"
# shellcheck disable=SC2086
python3 -I "$workdir/tool.py" "$image" 0 $lists
"$driver" --check "$image" >"$workdir/check.txt" || fail "name offset 0 counted as an error"
[ "$(grep -c '^event 50 ' "$workdir/check.txt")" = 6 ] || fail "not one report for each list"
"$driver" --check "$image" --fix >"$workdir/check.txt" || fail "not repaired"
[ "$(grep -c '^event 51 ' "$workdir/check.txt")" = 6 ] || fail "offsets not repaired"
# Events 11 to 14: clusters marked wrongly in the volume bitmap
if grep -q '^event 1[1-4] ' "$workdir/check.txt"; then fail "the clusters of the lists needed another repair"; fi
silent
same "after the repair"

# A list in a cluster of another file: the list goes, the cluster stays in use
cp "$base" "$image"
python3 -I "$workdir/tool.py" "$image" 0 small1.bin:big0.bin
"$driver" --check "$image" --fix >"$workdir/check.txt" || fail "shared cluster not repaired"
# Event 14: in use again before a later repair can give the cluster to another file
grep -q '^event 14 ' "$workdir/check.txt" || fail "the shared cluster was free during the repair"
silent
"$driver" --cat "$image" /big0.bin | tail -c +4097 >"$workdir/now.txt"
tail -c +4097 "$workdir/big" | cmp -s - "$workdir/now.txt" || fail "big0.bin has other data"
"$driver" --cat "$image" /small1.bin | cmp -s "$workdir/small" - || fail "small1.bin has other data"
echo "own record list smoke passed"
