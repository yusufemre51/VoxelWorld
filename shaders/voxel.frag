#version 330 core

in vec3 vNormal;
in vec2 vTexCoord;
in vec3 vWorldPosition;

uniform sampler2D atlasTexture;
uniform vec3 lightDirection;
uniform float ambientStrength;
uniform vec3 cameraPosition;
uniform float fogStart;
uniform float fogEnd;
uniform vec3 fogColor;
uniform vec3 tintColor;
uniform float tintStrength;

out vec4 FragColor;

void main()
{
    vec4 texel = texture(atlasTexture, vTexCoord);
    if (texel.a < 0.08) {
        discard;
    }
    float diffuse = max(dot(normalize(vNormal), normalize(-lightDirection)), 0.0);
    float brightness = clamp(ambientStrength + diffuse * (1.0 - ambientStrength), 0.0, 1.0);
    float fogAmount = clamp((distance(cameraPosition, vWorldPosition) - fogStart) / max(0.001, fogEnd - fogStart), 0.0, 1.0);
    vec3 tinted = mix(texel.rgb, tintColor, clamp(tintStrength, 0.0, 1.0));
    vec3 lit = mix(tinted * brightness, fogColor, fogAmount);
    FragColor = vec4(lit, texel.a);
}
