shader_type spatial;
render_mode cull_back, diffuse_burley, specular_schlick_ggx, depth_prepass_alpha;
#define SURFACE_TRANSPARENT
#include "res://surfaces/object.gdshaderinc"
