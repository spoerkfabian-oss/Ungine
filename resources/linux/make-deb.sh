#!/bin/sh
# Makes the Debian package (Ubuntu, Zorin, Mint, Debian) out of an unpacked Linux package (the .tar.gz
# cpack writes): Ungine in /opt/ungine, the commands `ungine` and `ungine-cli`, the entry with its icon in the app menu and
# the .ungineproj file type.
# Usage: make-deb.sh <unpacked folder> <version> <output .deb>      (needs dpkg-deb)
set -eu
tree=$1
version=$2
output=$3
here=$(cd "$(dirname "$0")" && pwd)
[ -x "$tree/bin/UngineEditor" ] || { echo "make-deb.sh: no bin/UngineEditor in '$tree'" >&2; exit 1; }

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
root=$work/root
share=$root/usr/share
mkdir -p "$root/opt/ungine" "$root/usr/bin" "$root/DEBIAN" "$share/applications" "$share/mime/packages" "$share/metainfo" \
         "$share/icons/hicolor/256x256/apps" "$share/icons/hicolor/256x256/mimetypes" "$share/doc/ungine"
cp -R "$tree/." "$root/opt/ungine/"
# The package does what this script does for the .tar.gz.
rm -f "$root/opt/ungine/bin/install-desktop-integration.sh"
# Tells the self-updater that the package manager owns this copy (DetectInstall, SelfUpdate.cpp).
echo deb > "$root/opt/ungine/package"
ln -s /opt/ungine/bin/UngineEditor "$root/usr/bin/ungine"
ln -s /opt/ungine/bin/UngineCli "$root/usr/bin/ungine-cli"
sed "s|@BIN@|/opt/ungine/bin|g" "$here/ungine-editor.desktop.in" > "$share/applications/ungine-editor.desktop"
cp "$here/ungine-mime.xml" "$share/mime/packages/ungine.xml"
cp "$here/ungine.metainfo.xml" "$share/metainfo/io.github.spoerkfabian_oss.Ungine.metainfo.xml"
cp "$here/../ungine.png" "$share/icons/hicolor/256x256/apps/ungine.png"
cp "$here/../ungine.png" "$share/icons/hicolor/256x256/mimetypes/application-x-ungine-project.png"
cp "$tree/LICENSE-MIT" "$tree/LICENSE-APACHE" "$share/doc/ungine/"
chmod -R u=rwX,go=rX "$root"

# X11, audio and Vulkan are loaded at run time, so nothing derives these from the program.
cat > "$root/DEBIAN/control" <<CONTROL
Package: ungine
Version: $version
Architecture: amd64
Maintainer: Ungine <ungine@users.noreply.github.com>
Installed-Size: $(du -sk "$root" | cut -f1)
Section: devel
Priority: optional
Homepage: https://github.com/spoerkfabian-oss/Ungine
Depends: libc6 (>= 2.38), libstdc++6 (>= 13), libgcc-s1, libvulkan1, libx11-6, libxext6, libxrender1, libxrandr2, libxinerama1, libxcursor1, libxi6, libxkbcommon0, libasound2t64 | libasound2, curl
Recommends: mesa-vulkan-drivers, pkexec | policykit-1, libpulse0, xdg-utils, zenity
Description: Ungine - game engine with an integrated editor
 Scene editor, visual scripting, physics, animation, audio and a Vulkan
 renderer. Projects can be packaged as games of their own.
CONTROL
cat > "$root/DEBIAN/postinst" <<'SCRIPT'
#!/bin/sh
set -e
command -v update-desktop-database >/dev/null && update-desktop-database -q /usr/share/applications || true
command -v update-mime-database >/dev/null && update-mime-database /usr/share/mime || true
command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -q -t /usr/share/icons/hicolor || true
SCRIPT
cp "$root/DEBIAN/postinst" "$root/DEBIAN/postrm"
chmod 755 "$root/DEBIAN/postinst" "$root/DEBIAN/postrm"
dpkg-deb -Zxz --root-owner-group --build "$root" "$output" > /dev/null
echo "built $output"
