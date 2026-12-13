/* photon_bake_mesh: imports a scene file (glTF, FBX, OBJ, ...) with assimp
 * and writes it in Photon's baked mesh format, which
 * ph_mesh_create_from_file loads without assimp.
 *
 * Usage: photon_bake_mesh <scene-file> <output.phmesh> */

#include "photon/photon_mesh.h"

#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 3)
    {
        fprintf(stderr, "usage: %s <scene-file> <output.phmesh>\n", argv[0]);
        return 2;
    }
    return ph_mesh_bake(argv[1], argv[2]) == PH_SUCCESS ? 0 : 1;
}
