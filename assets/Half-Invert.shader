*** Image
// iChannel0: frame
void mainImage(out vec4 color, vec2 pixel) {
    vec2 uv = pixel / iResolution.xy;
    vec4 inputColor = texture(iChannel0, uv);
    color = vec4(mix(inputColor.rgb, 1.0 - inputColor.rgb, step(0.5, uv.x)), inputColor.a);
}
