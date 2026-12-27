EXTRA_DIST =

AM_CFLAGS = \
  $(XORG_SERVER_CFLAGS) \
  $(XRDP_CFLAGS) \
  -DPACKAGE_VERSION_MAJOR=@package_version_major@ \
  -DPACKAGE_VERSION_MINOR=@package_version_minor@ \
  -DPACKAGE_VERSION_PATCHLEVEL=@package_version_patchlevel@ \
  -I$(top_srcdir)/module

pxvdirdskeyb_drv_la_LTLIBRARIES = pxvdirdskeyb_drv.la

pxvdirdskeyb_drv_la_LDFLAGS = -module -avoid-version

pxvdirdskeyb_drv_ladir = $(moduledir)/input

pxvdirdskeyb_drv_la_SOURCES = rdpKeyboard.c

pxvdirdskeyb_drv_la_LIBADD =
