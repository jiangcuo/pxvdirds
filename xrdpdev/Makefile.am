EXTRA_DIST =
EXTRA_FLAGS =
EXTRA_SOURCES =
EXTRA_HEADERS =
EXTRA_LIBS =


if WITH_GLAMOR
EXTRA_FLAGS += $(LIBDRM_CFLAGS) $(XORG_SERVER_GBM_CFLAGS) $(XORG_SERVER_EPOXY_CFLAGS) -DXORGXRDP_GLAMOR -DGLAMOR_FOR_XORG
EXTRA_SOURCES += xrdpdri2.c xrdpdri3.c
EXTRA_HEADERS += xrdpdri2.h xrdpdri3.h
EXTRA_LIBS += $(XORG_SERVER_GBM_LIBS) $(XORG_SERVER_EPOXY_LIBS)
endif

AM_CFLAGS = \
  $(XORG_SERVER_CFLAGS) \
  $(XRDP_CFLAGS) \
  -DPACKAGE_VERSION_MAJOR=@package_version_major@ \
  -DPACKAGE_VERSION_MINOR=@package_version_minor@ \
  -DPACKAGE_VERSION_PATCHLEVEL=@package_version_patchlevel@ \
  -I$(top_srcdir)/module \
  $(EXTRA_FLAGS)

noinst_HEADERS = xrdppresent.h $(EXTRA_HEADERS)

pxvdirds_drv_la_LTLIBRARIES = pxvdirds_drv.la

pxvdirds_drv_la_LDFLAGS = -module -avoid-version

pxvdirds_drv_ladir = $(moduledir)/drivers

pxvdirds_drv_la_SOURCES = xrdpdev.c xrdppresent.c $(EXTRA_SOURCES)

pxvdirds_drv_la_LIBADD = $(EXTRA_LIBS)

pxvdirdssysconfdir=$(sysconfdir)/pxvdi/xorg

dist_pxvdirdssysconf_DATA = \
  xorg.conf

