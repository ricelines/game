shader_type spatial;
render_mode cull_back, diffuse_burley, specular_schlick_ggx;
#define HORIZON_LIGHTING
#include "res://surfaces/object.gdshaderinc"
