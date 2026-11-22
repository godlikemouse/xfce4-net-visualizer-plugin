project('xfce4-net-visual', 'c',
  version: '0.1.0',
  license: 'GPL-2.0-or-later',
  meson_version: '>= 0.60',
  default_options: ['c_std=gnu11', 'warning_level=2', 'buildtype=debugoptimized'])

add_project_arguments('-Wno-unused-parameter', '-Wno-missing-field-initializers',
                      '-DG_LOG_DOMAIN="net-visual"',
                      '-DGETTEXT_PACKAGE="xfce4-net-visual"',
                      '-DNV_VERSION="@0@"'.format(meson.project_version()),
                      language: 'c')

gtk   = dependency('gtk+-3.0', version: '>= 3.22')
soup  = dependency('libsoup-3.0')
json  = dependency('json-glib-1.0')
panel = dependency('libxfce4panel-2.0', version: '>= 4.16')
xui   = dependency('libxfce4ui-2')
xutil = dependency('libxfce4util-1.0')
mmdb  = dependency('libmaxminddb')
m     = meson.get_compiler('c').find_library('m')

core_deps = [gtk, soup, json, xutil, mmdb, m]
core_src = files('src/nv-config.c', 'src/nv-net.c', 'src/nv-render.c',
                 'src/nv-geoip.c', 'src/nv-conn.c', 'src/nv-cam.c')

shared_module('netvisual',
  core_src + files('src/nv-plugin.c'),
  dependencies: core_deps + [panel, xui],
  install: true,
  install_dir: get_option('libdir') / 'xfce4' / 'panel' / 'plugins')

install_data('data/netvisual.desktop',
  install_dir: get_option('datadir') / 'xfce4' / 'panel' / 'plugins')

executable('nv-demo',
  core_src + files('src/demo.c'),
  dependencies: core_deps,
  install: false)
