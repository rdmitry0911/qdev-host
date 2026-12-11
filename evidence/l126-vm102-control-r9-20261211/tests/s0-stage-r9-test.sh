#!/bin/bash
# s0-stage-r9-test.sh - off-stand checks of stage-r9/l126-s0-r9.sh and stage-r9/l126-params-r9.sh (boundary doubles:
# qm, systemctl, the seq call; a private mount namespace with tmpfs /root and /usr/local/bin and overlays on /etc and
# /var/lib).  Not stand evidence.  Run: TMPDIR=<scratch> unshare -rm bash tests/s0-stage-r9-test.sh
set -u
W=$(cd "$(dirname "$0")/.." && pwd); D=$W/stage-r9
T=$(mktemp -d "${TMPDIR:-/tmp}/l126s0t.XXXXXX"); echo "TEMP $T"
PASS=0; FAIL=0; ok(){ if [ "$1" = 0 ]; then PASS=$((PASS+1)); echo "PASS $2"; else FAIL=$((FAIL+1)); echo "FAIL $2${3:+: $3}"; fi; }
mkdir -p $T/eu $T/ew $T/vu $T/vw $T/stub
git -C /srv/project/apple-virgl show 36e3bb49fa:scripts/stand/intx-watch/intx-watch.py > $T/watch.py \
  && [ "$(sha256sum < $T/watch.py | cut -c1-64)" = 06d5d2b5aceeccf74ff3a29d8ad4d3eeb60e3ba2a0c26c73c3ce402c7e4d4931 ] || { echo "SETUP: watcher"; exit 2; }
mount -t tmpfs none /root && mount -t tmpfs none /usr/local/bin \
  && mount -t overlay overlay -o lowerdir=/etc,upperdir=$T/eu,workdir=$T/ew /etc \
  && mount -t overlay overlay -o lowerdir=/var/lib,upperdir=$T/vu,workdir=$T/vw /var/lib \
  && mount -t tmpfs none /etc/systemd/system || { echo "SETUP: mounts failed"; exit 2; }
grep -q '^root:' /etc/passwd && [ "$(id -u)" = 0 ] || { echo "SETUP: not uid 0 in the namespace or no root in passwd"; exit 2; }
# stubs: qm, systemctl, timeout (the seq call only)
printf '#!/bin/sh\n[ "$1 $2" = "status 102" ] && { cat %s/qm.status; exit 0; }; echo "qm stub: $*" >&2; exit 1\n' $T > $T/stub/qm
printf '#!/bin/sh\ncase "$*" in *104-gpu0r*) cat %s/mainpid104;; *) cat %s/mainpid102;; esac\n' $T $T > $T/stub/systemctl
printf '#!/bin/sh\ncase "$2" in */l126-seq.sh) echo "SEQ CALLED [$*] cwd-K"; ls /root/uvg/l126/bin | tr "\\n" " "; echo; exit $(cat %s/seq.rc);; esac\nexec /usr/bin/timeout "$@"\n' $T > $T/stub/timeout
chmod +x $T/stub/*; export PATH=$T/stub:$PATH
D62=/etc/systemd/system/qdev-host-device@102-gpu0r.service.d/62-l125-vm102-smoke22.conf
fresh(){  # a released stand with the staged inputs and good params; K holds an earlier bin and params
  rm -rf /root/uvg /root/gl-arm64-lane /root/.ssh; mkdir -p /root/uvg/l126-in/r9 /root/uvg/intx-watch /root/uvg/l126/bin /root/gl-arm64-lane /root/.ssh
  cp $D/l126-seq.sh $D/l126-mon.py $D/l125-stand.sh $D/l125-procinv.py /root/uvg/l126-in/r9/
  cp $T/watch.py /root/uvg/intx-watch/intx-watch.py
  echo released > /root/gl-arm64-lane/lock.state; : > /root/uvg/.stand-102.lock
  echo old > /root/uvg/l126/bin/l126-seq.sh; echo oldp > /root/uvg/l126/params
  mkdir -p "$(dirname $D62)" /etc/qdev-host/units /etc/pve/qemu-server /var/lib/qdev-host/mem
  echo d62 > $D62; echo env > /etc/qdev-host/units/102-gpu0r.env; echo client > /usr/local/bin/qdev-panelctl
  cp $T/conf.fix /etc/pve/qemu-server/102.conf; cp $T/mem.fix /var/lib/qdev-host/mem/102.cfg
  echo 'status: stopped' > $T/qm.status; echo 0 > $T/mainpid102; echo 0 > $T/seq.rc
  { echo "DROPIN62_S0=$(sha256sum < $D62 | cut -c1-64)"; echo "ENV102_S0=$(sha256sum < /etc/qdev-host/units/102-gpu0r.env | cut -c1-64)"
    echo "CONF102_S0=f9d2b457af9655298b7e4c985092de6bfd0248614a45b63ce1a5bee4f3b334f3"
    echo "RCMEM_S0=fd9228eacb76187dadbcd8c7e4b84c0d7f38f891b75d8cc23528d30035349a15"
    echo "CLIENT_S0=$(sha256sum < /usr/local/bin/qdev-panelctl | cut -c1-64)"; echo "S0_OC=-"; echo "S0_OD=-"
    echo "GUEST_FP=SHA256:$(printf %043d 0 | tr 0 A)"; echo "GUEST_HOSTKEY=AAAAC3NzaC1lZDI1NTE5AAAAIB"; echo "GUEST_BUILD=25C56"; } > /root/uvg/l126-in/r9/params; }
# the reviewed tuple's 102.conf and mem/102.cfg bytes are not on this host: the wrapper compares params with the live
# files, so the doubles hash-match the pins only if we have the bytes.  Use stand-in bytes and patch the two pins in a
# copy of the wrapper (the only change; checked below by diff).
echo conf > $T/conf.fix; echo mem > $T/mem.fix; CS=$(sha256sum < $T/conf.fix | cut -c1-64); MS=$(sha256sum < $T/mem.fix | cut -c1-64)
S0=$T/l126-s0-r9.sh; sed -e "s/^CONF=f9d2b457af9655298b7e4c985092de6bfd0248614a45b63ce1a5bee4f3b334f3 /CONF=$CS /" \
  -e "s/^RCMEM=fd9228eacb76187dadbcd8c7e4b84c0d7f38f891b75d8cc23528d30035349a15 /RCMEM=$MS /" $D/l126-s0-r9.sh > $S0
[ "$(diff $D/l126-s0-r9.sh $S0 | grep -c '^[<>]')" = 4 ] || { echo "SETUP: the pin patch did not change exactly 2 lines"; exit 2; }
fixp(){ sed -i -e "s/^CONF102_S0=.*/CONF102_S0=$CS/" -e "s/^RCMEM_S0=.*/RCMEM_S0=$MS/" /root/uvg/l126-in/r9/params; }
run(){ bash $S0 > $T/out.txt 2>&1; echo $?; }
nochange(){ [ "$(cat /root/uvg/l126/bin/l126-seq.sh)" = old ] && [ "$(cat /root/uvg/l126/params)" = oldp ] && [ ! -e /root/uvg/l126-in/r9/s0-r9.out ] && ! ls -d /root/uvg/l126/archive-* >/dev/null 2>&1; }
[ "$(sha256sum < /dev/null | cut -c1-64)" ] || exit 2
# 1 happy path
fresh; fixp; rc=$(run)
A=$(ls -d /root/uvg/l126/archive-pre-r9-* 2>/dev/null)
ok $(( rc != 0 )) "happy: rc 0" "rc $rc; $(tail -3 $T/out.txt | paste -sd'|')"
ok $([ -n "$A" ] && [ "$(cat $A/bin/l126-seq.sh)" = old ] && [ "$(cat $A/params)" = oldp ] && (cd $A && sha256sum -c --quiet MANIFEST.sha256); echo $?) "happy: the earlier bin and params moved to archive-pre-r9-*, manifest verified"
ok $( (cd /root/uvg/l126/bin && printf '%s\n' "$(cd $D && sha256sum l126-seq.sh l126-mon.py l125-stand.sh l125-procinv.py)" | sha256sum -c --quiet --strict -) \
  && [ "$(stat -c '%a %U' /root/uvg/l126/bin/l126-seq.sh)" = "755 root" ] && [ "$(ls /root/uvg/l126/bin | wc -l)" = 4 ] \
  && cmp -s /root/uvg/l126/params /root/uvg/l126-in/r9/params && [ "$(stat -c %a /root/uvg/l126/params)" = 600 ]; echo $?) \
  "happy: the four pinned objects in K/bin (0755 root, nothing else) and params (0600, = staged)"
ok $(grep -q '^SEQ CALLED \[3000 /root/uvg/l126/bin/l126-seq.sh s0\]' /root/uvg/l126-in/r9/s0-r9.out && grep -q 'seq s0 rc=0' $T/out.txt \
  && grep -q 'binding: MON_SHA = the staged monitor 57a8282d62fd6716' $T/out.txt; echo $?) "happy: the binding line, then timeout 3000 K/bin/l126-seq.sh s0, output in s0-r9.out"
# 2 a second call is refused (s0-r9.out exists)
rc=$(run); ok $([ "$rc" = 9 ] && grep -q 's0-r9.out exists' $T/out.txt; echo $?) "second call refused (rc 9)" "rc $rc"
# refusals before any change
ref(){ local name=$1 pat=$2; shift 2; fresh; fixp; "$@"; rc=$(run)
  ok $([ "$rc" = 9 ] && grep -q -- "$pat" $T/out.txt && nochange; echo $?) "refuse $name (rc 9, nothing changed)" "rc $rc: $(grep -m1 REFUSE $T/out.txt)"; }
ref "a key missing" 'GUEST_BUILD missing' sed -i '/^GUEST_BUILD=/d' /root/uvg/l126-in/r9/params
ref "a key repeated" 'S0_OC repeated' sed -i '$a S0_OC=-' /root/uvg/l126-in/r9/params
ref "an unknown key" 'unknown key EXTRA' sed -i '$a EXTRA=1' /root/uvg/l126-in/r9/params
ref "a value with a space" 'not KEY=VALUE' sed -i 's/^S0_OD=-$/S0_OD=a b/' /root/uvg/l126-in/r9/params
ref "CONF102_S0 not the 8 GB tuple" 'not the reviewed 8 GB tuple' sed -i 's/^CONF102_S0=.*/CONF102_S0=0000000000000000000000000000000000000000000000000000000000000000/' /root/uvg/l126-in/r9/params
ref "DROPIN62_S0 not the live drop-in" 'DROPIN62_S0 is not the live' sh -c "echo changed > '$D62'"
ref "CLIENT_S0 not the live client" 'CLIENT_S0 is not the live' sh -c 'echo other > /usr/local/bin/qdev-panelctl'
ref "GUEST_FP malformed" 'GUEST_HOSTKEY/GUEST_FP malformed' sed -i 's/^GUEST_FP=.*/GUEST_FP=MD5:aa/' /root/uvg/l126-in/r9/params
ref "params absent" 'no regular file' rm /root/uvg/l126-in/r9/params
ref "a staged monitor altered" 'staged l126-mon.py is' sh -c 'echo "#" >> /root/uvg/l126-in/r9/l126-mon.py'
ref "a staged controller altered" 'staged l125-stand.sh is' sh -c 'echo "#" >> /root/uvg/l126-in/r9/l125-stand.sh'
ref "the watcher not at its pin" 'watcher is' sh -c 'echo "#" >> /root/uvg/intx-watch/intx-watch.py'
ref "the lock held" 'not stopped and released' sh -c 'echo held > /root/gl-arm64-lane/lock.state'
ref "a lock owner" 'not stopped and released' sh -c 'echo X > /root/gl-arm64-lane/lock.owner'
ref "VM 102 running" 'not stopped and released' sh -c "echo 'status: running' > $T/qm.status"
ref "102-gpu0r running" 'not stopped and released' sh -c "echo 4242 > $T/mainpid102"
fresh; fixp; flock -o /root/uvg/.stand-102.lock sleep 30 & FP1=$!; sleep 0.3; rc=$(run); kill $FP1; wait $FP1 2>/dev/null
ok $([ "$rc" = 9 ] && grep -q 'flock=held' $T/out.txt && nochange; echo $?) "refuse the stand flock held (rc 9, nothing changed)" "rc $rc"
ref "an L126 latch in K" 'earlier L126 records' sh -c 'echo x > /root/uvg/l126/L126.STOP'
ref "an earlier phase record in K" 'earlier L126 records' sh -c 'mkdir /root/uvg/l126/phase'
ref "an override (SEQ_DRY)" 'overrides set' export SEQ_DRY=1; unset SEQ_DRY
ref "an override (L126_LJ)" 'overrides set' export L126_LJ=x; unset L126_LJ
# the seq's rc is the wrapper's
fresh; fixp; echo 4 > $T/seq.rc; rc=$(run); ok $([ "$rc" = 4 ] && grep -q 'seq s0 rc=4' $T/out.txt; echo $?) "the seq's rc 4 is the wrapper's exit" "rc $rc"
# K absent: created 0700
fresh; fixp; rm -rf /root/uvg/l126; rc=$(run)
ok $([ "$rc" = 0 ] && [ "$(stat -c %a /root/uvg/l126)" = 700 ] && ! ls -d /root/uvg/l126/archive-* >/dev/null 2>&1; echo $?) "K absent: created 0700, nothing to archive, rc 0" "rc $rc"
# ---- the params draft (read-only)
P=$D/l126-params-r9.sh
pfresh(){ fresh; ssh-keygen -q -t ed25519 -N '' -f $T/gk -C x <<<y >/dev/null 2>&1; printf '10.99.0.131 %s\n' "$(cut -d' ' -f1,2 $T/gk.pub)" > /root/.ssh/known_hosts
  printf '10.99.0.132 %s\n' "$(cut -d' ' -f1,2 $T/gk.pub)" >> /root/.ssh/known_hosts; echo 0 > $T/mainpid104; }
pr(){ bash $P "$@" > $T/p.out 2> $T/p.err; echo $?; }
pfresh; bash -c 'exec -a qdev-host sleep 60' & SP1=$!; sleep 0.3; echo $SP1 > $T/mainpid104
rc=$(pr 25C56); FPX=$(ssh-keygen -l -f $T/gk.pub | awk '{print $2}')
ok $([ "$rc" = 3 ] && [ "$(grep -c '' $T/p.out)" = 10 ] && grep -q '^GUEST_HOSTKEY='"$(cut -d' ' -f2 $T/gk.pub)"'$' $T/p.out && grep -q "^GUEST_FP=$FPX\$" $T/p.out \
  && grep -q '^S0_OC=-$' $T/p.out && grep -q '^S0_OD=-$' $T/p.out && grep -q '^GUEST_BUILD=25C56$' $T/p.out && grep -q 'not the reviewed 8 GB tuple' $T/p.err; echo $?) \
  "params draft: ten lines (key from known_hosts, its fingerprint, no callbacks = -, the build); the stand-in tuple bytes are reported as drift (rc 3)" "rc $rc out [$(cut -c1-40 $T/p.out | paste -sd'|')] err [$(grep -v ' = sha256 of ' $T/p.err | paste -sd'|' | cut -c1-400)]"
kill $SP1 2>/dev/null; wait $SP1 2>/dev/null
cp $T/p.out /root/uvg/l126-in/r9/params; fixp; rc=$(run)
ok $([ "$rc" = 0 ]; echo $?) "the draft (tuple values patched for the stand-in bytes) passes l126-s0-r9.sh" "rc $rc $(grep -m1 REFUSE $T/out.txt)"
pfresh; printf '#!/bin/bash\nsleep 60\n' > $T/qd; chmod +x $T/qd; $T/qd --kms eDP-1 --on-connect /usr/local/bin/cb-on --on-disconnect 'a b' & SP3=$!; sleep 0.3; echo $SP3 > $T/mainpid104
rc=$(pr 25C56)
ok $([ "$rc" = 3 ] && grep -q '^S0_OC=/usr/local/bin/cb-on$' $T/p.out && ! grep -q '^S0_OD=' $T/p.out && grep -q 'S0_OD \[a b\] is empty or has a space' $T/p.err; echo $?) \
  "params draft: live callbacks read from /proc; a value with a space is reported and not printed" "rc $rc $(cat $T/p.err | paste -sd'|' | cut -c1-300)"
kill $SP3 2>/dev/null; wait $SP3 2>/dev/null
pfresh; echo 0 > $T/mainpid104; rc=$(pr 25C56)
ok $([ "$rc" = 3 ] && grep -q "no MainPID" $T/p.err && ! grep -q '^S0_O' $T/p.out; echo $?) "params draft: VM 104 not running is reported (S0 would STOP)" "rc $rc"
pfresh; printf '10.99.0.131 %s\n' "$(cut -d' ' -f1,2 $T/gk.pub)" >> /root/.ssh/known_hosts; rc=$(pr 25C56)
ok $([ "$rc" = 3 ] && grep -q 'has 2 ed25519 entries' $T/p.err && ! grep -q -e '^GUEST_HOSTKEY=' -e '^GUEST_FP=' $T/p.out; echo $?) "params draft: two guest keys are reported, none printed" "rc $rc"
rc=$(pr 'x y'); ok $([ "$rc" = 2 ]; echo $?) "params draft: a malformed build is a usage error"
ok $( [ -z "$(cd /root/uvg/l126-in/r9 && ls -A | grep -v -x -e l126-seq.sh -e l126-mon.py -e l125-stand.sh -e l125-procinv.py -e params -e s0-r9.out)" ]; echo $?) "the params draft writes nothing"
echo "SUMMARY pass=$PASS fail=$FAIL (temp $T)"; [ "$FAIL" = 0 ]
