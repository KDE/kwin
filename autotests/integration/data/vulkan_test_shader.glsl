/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#version 450

layout(set = 0, binding = 0) writeonly uniform image2D outputImage;
layout(set = 1, binding = 0) uniform sampler2D inputImage;

layout (local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

void main()
{
    if (any(greaterThanEqual(gl_GlobalInvocationID.xy, imageSize(outputImage)))) {
        return;
    }
    vec2 texCoords = (gl_GlobalInvocationID.xy + vec2(0.5)) / imageSize(outputImage);
    imageStore(outputImage, ivec2(gl_GlobalInvocationID.xy), texture(inputImage, texCoords));
}
