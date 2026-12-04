#!/bin/bash
# Read installed platform manuals and tool identities only; no workload or install.
uname -a
sw_vers
/usr/bin/perl -MConfig -e 'for my $k (qw(version osname d_flock d_fcntl useflock)) { print "$k=$Config{$k}\n" }'
/usr/bin/shasum -a 256 /bin/bash /usr/bin/perl
MANPAGER=cat /usr/bin/man 2 flock 2>/dev/null | /usr/bin/col -b
MANPAGER=cat /usr/bin/man 2 close 2>/dev/null | /usr/bin/col -b | /usr/bin/grep -i -A6 -B5 'lock\|reference' | head -65
MANPAGER=cat /usr/bin/man 2 execve 2>/dev/null | /usr/bin/col -b | /usr/bin/grep -i -A6 -B5 'close-on-exec\|file descriptors' | head -45
MANPAGER=cat /usr/bin/man 2 dup 2>/dev/null | /usr/bin/col -b | /usr/bin/grep -i -A5 -B5 'close-on-exec\|file descriptor' | head -50
MANPAGER=cat /usr/bin/man perlfunc 2>/dev/null | /usr/bin/col -b | /usr/bin/grep -A38 -m1 '^ *flock FILEHANDLE' | head -44
