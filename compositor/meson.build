project('taiji-compositor', 'c',
	version: '0.1.0',
	license: 'MIT',
	default_options: [
		'c_std=c11',
		'warning_level=2',
	])

add_project_arguments('-DWLR_USE_UNSTABLE', '-D_GNU_SOURCE', language: 'c')

cc = meson.get_compiler('c')
wlroots = dependency('wlroots-0.20', version: '>=0.20.0')
wayland_server = dependency('wayland-server')
wayland_client = dependency('wayland-client')
xkbcommon = dependency('xkbcommon')
egl = dependency('egl')
glesv2 = dependency('glesv2')
libpng = dependency('libpng')
libdrm = dependency('libdrm')

wayland_scanner = find_program('wayland-scanner')

vk_xml = files('protocols/virtual-keyboard-unstable-v1.xml')
vk_header = custom_target('virtual-keyboard-client-header',
	input: vk_xml,
	output: 'virtual-keyboard-unstable-v1-client-protocol.h',
	command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
vk_code = custom_target('virtual-keyboard-client-code',
	input: vk_xml,
	output: 'virtual-keyboard-unstable-v1-protocol.c',
	command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])

vp_xml = files('protocols/wlr-virtual-pointer-unstable-v1.xml')
vp_header = custom_target('wlr-virtual-pointer-client-header',
	input: vp_xml,
	output: 'wlr-virtual-pointer-unstable-v1-client-protocol.h',
	command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
vp_code = custom_target('wlr-virtual-pointer-client-code',
	input: vp_xml,
	output: 'wlr-virtual-pointer-unstable-v1-protocol.c',
	command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])

# The Arch wlroots0.20 package ships wlr/types/wlr_layer_shell_v1.h but not
# this generated header, so generate it from the matching wlroots XML.
layer_xml = files('protocols/wlr-layer-shell-unstable-v1.xml')
layer_header = custom_target('wlr-layer-shell-server-header',
	input: layer_xml,
	output: 'wlr-layer-shell-unstable-v1-protocol.h',
	command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'])

compositor_sources = [
	'src/main.c',
	'src/server.c',
	'src/output.c',
	'src/input.c',
	'src/view.c',
	'src/xdg_shell.c',
	'src/layer_shell.c',
	'src/ipc.c',
	'src/xwayland.c',
	'src/osd.c',
	'src/blur.c',
	'src/wallpaper.c',
	'src/thumbnail.c',
	'src/text_input.c',
	layer_header,
]

executable('taiji-compositor',
	compositor_sources,
	include_directories: include_directories('include'),
	dependencies: [wlroots, wayland_server, xkbcommon, egl, glesv2, libpng, libdrm],
	install: false)

executable('taiji-input-probe',
	['tools/input_probe.c', vk_header, vk_code, vp_header, vp_code],
	include_directories: include_directories('.', 'include'),
	dependencies: [wayland_client, xkbcommon],
	install: false)

executable('taiji-compositor-ctl',
	['tools/taiji_ctl.c'],
	install: false)

executable('taiji-uinput-touch',
	['tools/uinput_touch.c'],
	install: false)

xcb = dependency('xcb', required: false)
if xcb.found()
	executable('taiji-x11-probe',
		['tools/x11_probe.c'],
		dependencies: [xcb],
		install: false)
endif
