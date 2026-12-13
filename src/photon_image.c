#include "photon/photon_image.h"
#include "photon/photon_error.h"
#include "photon/photon_log.h"

#include "stb_image.h"

/* Loads a Radiance .hdr (or any stb_image format) as linear float RGBA. */
PhStatus ph_hdr_image_load(const char *path, float **ppRgba, uint32_t *pWidth, uint32_t *pHeight)
{
    PH_NULL_CHECK(PH_LOG_ERROR, path);
    PH_NULL_CHECK(PH_LOG_ERROR, ppRgba);
    PH_NULL_CHECK(PH_LOG_ERROR, pWidth);
    PH_NULL_CHECK(PH_LOG_ERROR, pHeight);

    int    w = 0, h = 0, channels = 0;
    float *pixels = stbi_loadf(path, &w, &h, &channels, 4);
    if (!pixels)
    {
        PH_LOG_ERROR("Can't load %s: %s", path, stbi_failure_reason());
        return PH_ERR_INVALID_ARG;
    }

    *ppRgba  = pixels;
    *pWidth  = (uint32_t)w;
    *pHeight = (uint32_t)h;
    return PH_SUCCESS;
}

void ph_hdr_image_free(float *pRgba)
{
    stbi_image_free(pRgba);
}
