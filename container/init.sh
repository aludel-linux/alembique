#!/bin/bash
# First thing in the container: undo what an unprivileged copy cannot keep, then run the command.
[[ -d /src/container ]] || { echo "init.sh changes the system it runs in: only with container/run.sh" >&2; exit 2; }
chown 250:250 /var/cache/distfiles /var/log/portage /var/lib/portage /var/cache/edb /var/cache/edb/dep 2>/dev/null
[[ -e /etc/shadow ]] || { touch /etc/shadow /etc/gshadow; pwconv; grpconv; } 2>/dev/null
chmod 2775 /var/cache/distfiles
mkdir -p /work/tmp /var/cache/ccache
chown 250:250 /work/tmp; chmod 1777 /work/tmp
cat >> /etc/portage/make.conf <<CONF
PORTAGE_TMPDIR="/work/tmp"
FEATURES="\${FEATURES} -ccache -news"
EMERGE_DEFAULT_OPTS=""
MAKEOPTS="-j${ALM_JOBS:-6}"
CONF
if [[ ${ALM_NET-} ]]; then
	echo 'DISTDIR="/work/distfiles"' >> /etc/portage/make.conf
	chown 250:250 /work/distfiles; chmod 2775 /work/distfiles
fi
exec "$@"
