qt_add_library(quickshell-core STATIC
	plugin.cpp
	shell.cpp
	variants.cpp
	rootwrapper.cpp
	reload.cpp
	rootwrapper.cpp
	qmlglobal.cpp
	qmlscreen.cpp
	region.cpp
	persistentprops.cpp
	singleton.cpp
	generation.cpp
	scan.cpp
	scanenv.cpp
	qsintercept.cpp
	incubator.cpp
	animationdriver.cpp
	lazyloader.cpp
	easingcurve.cpp
	iconimageprovider.cpp
	icontheme.cpp
	imageprovider.cpp
	transformwatcher.cpp
	boundcomponent.cpp
	model.cpp
	elapsedtimer.cpp
	desktopentry.cpp
	desktopentrymonitor.cpp
	platformmenu.cpp
	qsmenu.cpp
	retainable.cpp
	popupanchor.cpp
	types.cpp
	qsmenuanchor.cpp
	clock.cpp
	logging.cpp
	filelock.cpp
	paths.cpp
	instanceinfo.cpp
	common.cpp
	iconprovider.cpp
	stringmap.hpp
	scriptmodel.cpp
	colorquantizer.cpp
	toolsupport.cpp
	diskcache.cpp
	streamreader.cpp
	debuginfo.cpp
	pagedrop.cpp
)

qt_add_qml_module(quickshell-core
	URI Quickshell
	VERSION 0.1
	DEPENDENCIES QtQuick
	OPTIONAL_IMPORTS Quickshell._Window
	DEFAULT_IMPORTS Quickshell._Window
)

target_link_libraries(quickshell-core PRIVATE Qt::Quick Qt::QuickPrivate Qt::Widgets quickshell-build)

if (UNIX_DESKTOP)
	pkg_check_modules(libdrm REQUIRED IMPORTED_TARGET libdrm)
	target_link_libraries(quickshell-core PRIVATE PkgConfig::libdrm)
endif()

if (WAYLAND)
	target_compile_definitions(quickshell-core PRIVATE QS_WAYLAND)
	target_link_libraries(quickshell-core PRIVATE quickshell-wayland-activation)
endif()

qs_module_pch(quickshell-core SET large)

target_link_libraries(quickshell PRIVATE quickshell-coreplugin)

if (BUILD_TESTING)
	add_subdirectory(test)
endif()
