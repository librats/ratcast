# The system's libva, not vcpkg's: FFmpeg's `vaapi` feature (release.yml's
# Linux job) builds against the runner's (libva-dev, found by pkg-config), the
# oldest the AppImage meets. A machine's VA drivers (Mesa's, Intel's) belong
# to its own libva — each exports the entry of the libva it was built for,
# which an older one does not look for, and lies where only the system's
# looks — so the AppImage carries none but a fallback for a system with none
# (release.yml), and links what any libva 2.20 or later has.
set(VCPKG_POLICY_EMPTY_PACKAGE enabled)
