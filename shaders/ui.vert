#version 330 core

layout (location = 0) in vec2 aPosition;
layout (location = 1) in vec4 aColor;
layout (location = 2) in vec2 aTexCoord;
layout (location = 3) in float aUseTexture;

uniform float screenWidth;
uniform float screenHeight;

out vec4 vColor;
out vec2 vTexCoord;
out float vUseTexture;

void main()
{
    vec2 ndc = vec2((aPosition.x / screenWidth) * 2.0 - 1.0, 1.0 - (aPosition.y / screenHeight) * 2.0);
    vColor = aColor;
    vTexCoord = aTexCoord;
    vUseTexture = aUseTexture;
    gl_Position = vec4(ndc, 0.0, 1.0);
}