# A hook of the AppImage's AppRun (release.yml), sourced before ratcast
# starts. The app links libva, as FFmpeg's VAAPI does, and the AppImage
# carries none in its libraries: the system's VA drivers fit the system's
# libva alone. On a system with no libva at all, the copy the AppImage keeps
# apart (usr/lib/libva-fallback) is found instead — it finds no driver, and
# the app decodes and encodes on the CPU. Where ldconfig is not to be had,
# the system is taken to have its own: a copy older than its drivers would
# hide them.

ratcast_has_libva() {
    local ldconfig
    for ldconfig in ldconfig /sbin/ldconfig /usr/sbin/ldconfig; do
        if command -v "$ldconfig" > /dev/null 2>&1; then
            local libraries
            libraries=$("$ldconfig" -p 2> /dev/null) || return 0
            grep -qF 'libva.so.2 ' <<< "$libraries" && grep -qF 'libva-drm.so.2 ' <<< "$libraries"
            return
        fi
    done
    return 0
}

if ! ratcast_has_libva; then
    export LD_LIBRARY_PATH="${APPDIR:-$(dirname "$(readlink -f "$0")")}/usr/lib/libva-fallback${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
unset -f ratcast_has_libva
