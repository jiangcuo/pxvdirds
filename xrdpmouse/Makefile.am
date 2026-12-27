EXTRA_DIST =

AM_CFLAGS = \
  $(XRDP_CFLAGS) \
  $(XORG_SERVER_CFLAGS) \
  -DPACKAGE_VERSION_MAJOR=@package_version_major@ \
  -DPACKAGE_VERSION_MINOR=@package_version_minor@ \
  -DPACKAGE_VERSION_PATCHLEVEL=@package_version_patchlevel@ \
  -I$(top_srcdir)/module

pxvdirdsmouse_drv_la_LTLIBRARIES = pxvdirdsmouse_drv.la

pxvdirdsmouse_drv_la_LDFLAGS = -module -avoid-version

pxvdirdsmouse_drv_ladir = $(moduledir)/input

pxvdirdsmouse_drv_la_SOURCES = rdpMouse.c

pxvdirdsmouse_drv_la_LIBADD =
