# CPack stages the same install tree as makepkg, including Fcitx's absolute
# addon directory (multiarch on Debian/Ubuntu, lib64 on Fedora/openSUSE).
set(CPACK_SET_DESTDIR ON)
set(CPACK_PACKAGE_RELOCATABLE OFF)
set(CPACK_PACKAGE_CONTACT "YunType maintainers <ntr5uki@users.noreply.github.com>")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/ntr5uki/yuntype")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "YunType full-sentence pinyin conversion module for Fcitx 5")
set(CPACK_PACKAGE_CHECKSUM SHA256)
install(FILES README.md DESTINATION "${CMAKE_INSTALL_DOCDIR}")

if(YUNTYPE_DISTRO MATCHES "^(debian|ubuntu)$")
    set(CPACK_GENERATOR DEB)
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_DEBIAN_PACKAGE_SECTION utils)
    set(CPACK_DEBIAN_PACKAGE_RELEASE "${YUNTYPE_PACKAGE_RELEASE}")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS
        "fcitx5 (>= ${FCITX_CORE_DEP}), curl, ca-certificates, python3, python3-gi, gir1.2-gtk-4.0, gir1.2-adw-1 (>= 1.2)")
    set(CPACK_DEBIAN_PACKAGE_SUGGESTS fcitx5-pinyin)
    set(CPACK_STRIP_FILES ON)
    install(FILES LICENSE DESTINATION "${CMAKE_INSTALL_DOCDIR}" RENAME copyright)
elseif(YUNTYPE_DISTRO MATCHES "^(fedora|opensuse-leap|opensuse-tumbleweed)$")
    set(CPACK_GENERATOR RPM)
    set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
    set(CPACK_RPM_PACKAGE_RELEASE "${YUNTYPE_PACKAGE_RELEASE}")
    set(CPACK_RPM_PACKAGE_LICENSE MIT)
    set(CPACK_RPM_PACKAGE_URL "${CPACK_PACKAGE_HOMEPAGE_URL}")
    set(CPACK_RPM_PACKAGE_REQUIRES "fcitx5 >= ${FCITX_CORE_DEP}, curl, ca-certificates, python3, python3-gobject")
    if(YUNTYPE_DISTRO STREQUAL "fedora")
        # Fedora splits cairo-1.0.typelib out of GTK's hard dependencies.
        string(APPEND CPACK_RPM_PACKAGE_REQUIRES ", gtk4, libadwaita >= 1.2, gobject-introspection")
    else()
        string(APPEND CPACK_RPM_PACKAGE_REQUIRES ", typelib-1_0-Gtk-4_0, typelib-1_0-Adw-1 >= 1.2")
    endif()
    # Shared paths must remain owned by Fcitx / the base system.
    set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
        "${FCITX_INSTALL_ADDONDIR}" "${FCITX_INSTALL_PKGDATADIR}" "${FCITX_INSTALL_PKGDATADIR}/addon"
        "/usr/share/applications" "/usr/share/doc" "/usr/share/licenses"
        "/usr/share/icons" "/usr/share/icons/hicolor"
        "/usr/share/icons/hicolor/scalable" "/usr/share/icons/hicolor/scalable/apps")
    install(FILES LICENSE DESTINATION "share/licenses/${PROJECT_NAME}")
else()
    message(FATAL_ERROR "Unsupported packaging target: ${YUNTYPE_DISTRO}")
endif()
include(CPack)
