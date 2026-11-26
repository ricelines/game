// Three wavelengths cross at different speeds. The footprint filter suppresses
// subpixel waves at a distance so highlights stay stable as the camera moves.
uniform float ripple_m = 0.0;

vec2 wave_gradient(vec2 point, vec2 k, float phase, float amplitude) {
 float angle = dot(point, k);
 float visible = 1.0 - smoothstep(1.0, 3.0, fwidth(angle));
 return amplitude * k * cos(angle + phase) * visible;
}

vec2 water_gradient(vec2 point, float seconds) {
 // Slowly varying currents bend the long crests and break up the shorter wave trains.
 vec2 current = vec2(
  sin(dot(point, vec2(0.37, 0.61)) + 0.27 * seconds),
  sin(dot(point, vec2(-0.49, 0.28)) - 0.31 * seconds + 1.6)
 );
 vec2 patch = point + 0.57 * current;
 float breeze = 0.68 + 0.22 * sin(dot(point, vec2(0.76, -0.34)) - 0.42 * seconds);
 vec2 slope = wave_gradient(patch, vec2(4.2, 2.2), -1.85 * seconds, 0.61);
 slope += wave_gradient(point - 0.39 * current, vec2(-5.3, 4.6), 2.45 * seconds + 1.1, 0.48);
 slope += wave_gradient(patch, vec2(7.1, -9.3), -3.14 * seconds + 0.7, 0.24);
 slope += wave_gradient(point + 0.25 * current.yx, vec2(13.7, 6.8), 3.24 * seconds, 0.095);
 return ripple_m * breeze * slope;
}
