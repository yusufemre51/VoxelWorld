#version 330 core

in vec4 vColor;
in vec2 vTexCoord;
in float vUseTexture;

uniform sampler2D uiTexture;

out vec4 FragColor;

void main()
{
    vec4 sampled = texture(uiTexture, vTexCoord);
    FragColor = mix(vColor, sampled * vColor, step(0.5, vUseTexture));
}