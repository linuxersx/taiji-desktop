/*
 * pm_console_mesh.h -- GBA / GBC / DMG console shells modelled by
 * tools/gen_console.py. Generated file; do not edit.
 */
#ifndef PM_CONSOLE_MESH_H
#define PM_CONSOLE_MESH_H

#include "pm_render3d.h"

namespace pm {

/* body (shell incl. screen well), screen (plate inside the well), controls. */
void build_gba_console(Mesh* body, Mesh* screen, Mesh* controls, float* w, float* h, float* d);
void build_gbc_console(Mesh* body, Mesh* screen, Mesh* controls, float* w, float* h, float* d);
void build_dmg_console(Mesh* body, Mesh* screen, Mesh* controls, float* w, float* h, float* d);

}  // namespace pm

#endif
