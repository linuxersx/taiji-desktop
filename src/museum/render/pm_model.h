/*
 * pm_model.h -- compact console models (.pmm), converted from the extracted
 * GLBs by tools/glb2pmm.py. One part per material, base colour included.
 */
#ifndef PM_MODEL_H
#define PM_MODEL_H

#include <string>
#include <vector>

#include "pm_render3d.h"

namespace pm {

struct ModelPart {
    Mesh mesh;
    Color3 base{0.6f, 0.6f, 0.6f};
    int role = 3; /* 0 shell, 1 controls, 2 screen, 3 detail, 4 cavity */
    float opacity = 1.0f;
};

/* Loads a .pmm file. Returns false when the file is missing or malformed. */
bool load_pmm(const std::string& path, std::vector<ModelPart>* out);

}  // namespace pm

#endif
