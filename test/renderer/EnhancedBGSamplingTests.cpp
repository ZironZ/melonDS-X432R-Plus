// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <QCoreApplication>
#include <QFile>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

static void Require(bool ok, const char* message)
{
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

// Exercise the actual compositor's sampling function with a colored finite
// map, including fractional boundary positions and several full map periods.
// No ROM or game-specific geometry is needed. Caller owns the GL context.
void RunEnhancedBGSamplingTests()
{
    auto* gl = QOpenGLContext::currentContext()->extraFunctions();
    QFile file(QString(SHADER_SOURCE_DIR) + "/2DCompositorFS.glsl");
    Require(file.open(QIODevice::ReadOnly), "compositor source");
    QByteArray source = file.readAll();
    { QFile lib(QStringLiteral(SHADER_SOURCE_DIR) + "/CachedOBJArtwork.glsl");
      Require(lib.open(QIODevice::ReadOnly), "shader library");
      source.replace("// CACHED_OBJ_ARTWORK", lib.readAll()); }
    { QFile lib(QStringLiteral(SHADER_SOURCE_DIR) + "/AffineOBJStack.glsl");
      Require(lib.open(QIODevice::ReadOnly), "shader library");
      source.replace("// AFFINE_OBJ_STACK", lib.readAll()); }
    { QFile lib(QStringLiteral(SHADER_SOURCE_DIR) + "/../PixelCenterSampling.h");
      Require(lib.open(QIODevice::ReadOnly), "shader library");
      source.replace("// SHARED_PIXEL_CENTER_SAMPLING", lib.readAll()); }
    QFile merge(QString(SHADER_SOURCE_DIR) + "/2DResolvedOBJMergeFS.glsl");
    Require(merge.open(QIODevice::ReadOnly), "ordinary OBJ shader library");
    auto mergeSource = merge.readAll();
    mergeSource.replace("#version 140", "");
    source.replace("// SHARED_RESOLVED_ORDINARY_OBJ", mergeSource);
    QFile weights(QString(SHADER_SOURCE_DIR)+"/Spline36Weights.glsl");
    QFile filtering(QString(SHADER_SOURCE_DIR)+"/BGSourceSpline36.glsl");
    QFile coverage(QString(SHADER_SOURCE_DIR)+"/BGSourceCoverage.glsl");
    Require(weights.open(QIODevice::ReadOnly)&&filtering.open(QIODevice::ReadOnly)&&coverage.open(QIODevice::ReadOnly),"shared BG source filter");
    source.replace("// SHARED_BG_SOURCE_SPLINE36",weights.readAll()+filtering.readAll()+coverage.readAll());
    QFile rules(QString(SHADER_SOURCE_DIR) + "/../LayerCompositionRules.h");
    Require(rules.open(QIODevice::ReadOnly), "shared layer composition rules");
    auto sharedRules=rules.readAll();
    if(QCoreApplication::arguments().contains("--broken-coverage-rounding"))
        sharedRules.replace("mixed + vec4(0.5)","mixed");
    source.replace("// SHARED_LAYER_COMPOSITION_RULES", sharedRules);
    source.replace("\r\n", "\n");
    if (QCoreApplication::arguments().contains("--drop-ordinary-under-affine"))
        source.replace("return ResolvePresentationCoverage(background, material, coverage.r);",
                       "return background;");

    if (QCoreApplication::arguments().contains("--drop-second-affine"))
        source.replace("vec4 art = StackArtworkAt(source, pos);", "if (next == 2) continue; vec4 art = StackArtworkAt(source, pos);");

    source.replace("void main()", "void UnusedCompositorMain()");
    if (QCoreApplication::arguments().contains("--broken-bg-domain"))
    {
        // Reintroduce the old infinite edge coverage, keeping RGB unchanged.
        source.replace("if (clampLayer)\n    {\n        c00.a *=", "if (false)\n    {\n        c00.a *=");
        source.replace("if (clampLayer)\n            pointColor.a *=", "if (false)\n            pointColor.a *=");
    }
    if (QCoreApplication::arguments().contains("--broken-bg-wrap"))
        source.replace("normalizedCoord = fract(normalizedCoord);", "normalizedCoord = normalizedCoord;");
    QFile frozen(QString(SHADER_SOURCE_DIR)+"/../../test/renderer/reference/2DCompositorFS-before-shared-source-spline.glsl");
    Require(frozen.open(QIODevice::ReadOnly),"frozen coverage arithmetic");
    auto old=frozen.readAll();old.replace("\r\n","\n");
    const auto mixBegin=old.indexOf("        vec4 mixed = mix(vec4(presentationUnderlay), vec4(col1),");
    const auto assignment=old.indexOf("        col1 = ivec4(clamp(mixed + vec4(0.5)",mixBegin);
    const auto mixEnd=old.indexOf('\n',assignment);
    Require(mixBegin>=0&&assignment>mixBegin&&mixEnd>assignment,"frozen coverage body exists");
    source+="\nivec4 FrozenPresentationCoverage(ivec4 presentationUnderlay,ivec4 col1,float visualCoverage1){\n"+
        old.mid(mixBegin,mixEnd-mixBegin)+"\nreturn col1;\n}\n";
    source += R"(
uniform sampler2D TestSource;
uniform bool TestOBJOverlap, TestAffineStack;
uniform ivec3 TestOrder; // affine order, BG priority, blend target
uniform vec2 TestPosition;
uniform bool TestClamp,TestMixCoverage;
uniform ivec4 TestUnderlay,TestWinner;
uniform float TestCoverage;
void main() {
    if (TestAffineStack) {
        gBGPrio = ivec4(2); gEnable3D = false;
        gBlendCnt = TestOrder.z; gBlendEffect = 0; gBlendCoef = ivec3(8,8,0);
        vec4 layers[6]; for (int i = 0; i < 6; ++i) layers[i] = vec4(0);
        vec3 result;
        bool used = ResolveAffineStack(ivec2(0), false, layers, 48u, ivec3(0), result);
        oColor = vec4(result, used ? 1.0 : 0.0);
        return;
    }
    if (TestOBJOverlap) {
        gBGPrio = ivec4(TestOrder.y);
        gBlendCnt = TestOrder.z;
        gBlendEffect = 0;
        gBlendCoef = ivec3(8, 8, 0);
        ivec4 bg = ivec4(0, 0, 48, 32);
        ivec4 under = ResolveOrdinaryUnderAffine(ivec2(0), TestOrder.x, bg, bg, 1, true);
        ivec4 front = ResolveExposedWinner(ivec4(48, 0, 0, 32), 16, TestWinner.x, bg, 1, true);
        oColor = vec4(ResolvePresentationCoverage(under, front, TestCoverage));
        return;
    }
    if(TestMixCoverage){
        ivec4 reference=FrozenPresentationCoverage(TestUnderlay,TestWinner,TestCoverage);
        ivec4 actual=ResolvePresentationCoverage(TestUnderlay,TestWinner,TestCoverage);
        oColor=vec4(abs(actual-reference));return;
    }
    oColor = FetchLayerEnhanced(TestSource, TestSource, TestPosition,
        ivec2(4), TestClamp, true, true, false, false, vec3(0));
}
)";
    QOpenGLShaderProgram shader;
    Require(shader.addShaderFromSourceCode(QOpenGLShader::Vertex,
        "#version 140\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0,1);}"), "BG sampling vertex");
    bool compiled = shader.addShaderFromSourceCode(QOpenGLShader::Fragment, source);
    if (!compiled) std::fprintf(stderr, "%s\n", shader.log().toUtf8().constData());
    Require(compiled && shader.link() && shader.bind(), "BG sampling shader");
    std::array<float, 4*4*4> pixels {};
    for (int y=0; y<4; ++y) for (int x=0; x<4; ++x)
    {
        auto* p = &pixels[(y*4+x)*4];
        p[0]=(x+1)/5.f; p[1]=(y+1)/5.f; p[2]=0.25f;
        p[3]=(x+y+1)/8.f; // Nonuniform alpha tests real interpolation, not just clipping.
    }
    GLuint textures[2], fb, vao;
    gl->glGenTextures(2, textures); gl->glGenFramebuffers(1, &fb); gl->glGenVertexArrays(1, &vao);
    gl->glBindVertexArray(vao); gl->glBindFramebuffer(GL_FRAMEBUFFER, fb);
    gl->glActiveTexture(GL_TEXTURE0);
    for (int i=0; i<2; ++i)
    {
        gl->glBindTexture(GL_TEXTURE_2D, textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, i==0?4:1, i==0?4:1, 0, GL_RGBA, GL_FLOAT, i==0?pixels.data():nullptr);
    }
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[1], 0);
    Require(gl->glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE, "BG sampling framebuffer");
    GLenum output=GL_COLOR_ATTACHMENT0; gl->glDrawBuffers(1, &output); gl->glReadBuffer(output);
    gl->glViewport(0,0,1,1); gl->glDisable(GL_BLEND); gl->glDisable(GL_SCISSOR_TEST);
    gl->glBindTexture(GL_TEXTURE_2D, textures[0]);
    shader.setUniformValue("TestSource",0);
    shader.setUniformValue("OrdinaryPresentationTex", 1);
    shader.setUniformValue("NativeOrdinaryOBJLayerTex", 2);
    int cases=0;
    const std::array<std::array<float,2>,9> positions {{{1.25f,2.25f},{1.25f,-1.75f},
        {5.25f,6.25f},{-6.75f,-5.75f},{-0.25f,1.25f},{3.9f,2.25f},
        {4.25f,4.25f},{0.f,0.f},{4.f,2.25f}}};
    for (int alpha=-1; alpha<=4; ++alpha) for (bool linear : {false,true})
    for (bool noWrap : {false,true}) for (bool finite : {false,true})
    for (auto pos : positions)
    {
        shader.setUniformValue("uExplicitAlphaReconstruction",alpha);
        shader.setUniformValue("uExplicitLinearRGB",linear);
        shader.setUniformValue("uLayerFilterNoWrap",noWrap);
        shader.setUniformValue("TestClamp",finite);
        shader.setUniformValue("TestPosition",pos[0],pos[1]);
        for (GLenum axis : {GL_TEXTURE_WRAP_S,GL_TEXTURE_WRAP_T})
            gl->glTexParameteri(GL_TEXTURE_2D,axis,finite?GL_CLAMP_TO_BORDER:GL_REPEAT);
        gl->glDrawArrays(GL_TRIANGLES,0,3);
        std::array<float,4> actual {};
        gl->glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,actual.data());
        Require(gl->glGetError()==GL_NO_ERROR,"BG sampling GL error");
        auto fetch = [&](int x,int y,bool legacy) {
            bool outside=x<0||y<0||x>=4||y>=4;
            if (finite && outside && legacy) return std::array<float,4>{};
            if (finite || (!legacy && noWrap)) {x=std::clamp(x,0,3);y=std::clamp(y,0,3);}
            else {x=(x%4+4)%4;y=(y%4+4)%4;}
            std::array<float,4> p; std::copy_n(&pixels[(y*4+x)*4],4,p.begin());
            if (finite && outside) p[3]=0;
            return p;
        };
        auto center=pos;
        if (!finite) for (auto& v:center) v-=std::floor(v/4.f)*4.f;
        auto point=fetch(int(std::floor(center[0])),int(std::floor(center[1])),alpha<0);
        int bx=int(std::floor(center[0]-0.5f)),by=int(std::floor(center[1]-0.5f));
        float fx=center[0]-0.5f-bx,fy=center[1]-0.5f-by;
        auto a=fetch(bx,by,false),b=fetch(bx+1,by,false),c=fetch(bx,by+1,false),d=fetch(bx+1,by+1,false);
        auto expected=point;
        if (alpha>=0) for (int channel=0; channel<4; ++channel)
        {
            bool interpolate=channel==3 ? alpha!=0 && alpha!=4 : linear;
            if (interpolate) expected[channel]=(a[channel]*(1-fx)+b[channel]*fx)*(1-fy)+(c[channel]*(1-fx)+d[channel]*fx)*fy;
        }
        if (expected[3]<=0) expected={};
        for (int channel=0; channel<4; ++channel) if (std::abs(expected[channel]-actual[channel])>0.0001f)
        {
            std::fprintf(stderr,"alpha=%d linear=%d noWrap=%d finite=%d pos=%g,%g channel=%d expected=%g actual=%g\n",
                alpha,linear,noWrap,finite,pos[0],pos[1],channel,expected[channel],actual[channel]);
            Require(false,"enhanced BG sampling domain/wrap/interpolation");
        }
        ++cases;
    }
    shader.setUniformValue("TestMixCoverage",1);
    const std::array<std::array<int,4>,5> operands{{{0,0,0,0},{63,63,63,63},{31,1,48,16},{7,59,13,31},{-4,67,31,15}}};
    int mixes=0;
    for(const auto& underlay:operands)for(const auto& winner:operands)
        for(float coverage:{-1.0f,0.0f,0.125f,0.25f,0.5f,0.75f,0.875f,1.0f,2.0f}){
            gl->glUniform4i(shader.uniformLocation("TestUnderlay"),underlay[0],underlay[1],underlay[2],underlay[3]);
            gl->glUniform4i(shader.uniformLocation("TestWinner"),winner[0],winner[1],winner[2],winner[3]);
            shader.setUniformValue("TestCoverage",coverage);gl->glDrawArrays(GL_TRIANGLES,0,3);
            std::array<float,4> differences{};gl->glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,differences.data());
            Require(gl->glGetError()==GL_NO_ERROR,"coverage GL error");
            Require(std::all_of(differences.begin(),differences.end(),[](float value){return value==0.0f;}),"coverage mix differs from frozen OpenGL arithmetic");++mixes;
        }
    std::printf("%d coverage arithmetic cases match frozen OpenGL exactly.\n",mixes);
    // Feed the compositor independent ordinary artwork and native ownership.
    // RGB channels distinguish the front sprite, lower sprite and background.
    shader.setUniformValue("TestOBJOverlap", 1);
    shader.setUniformValue("uScaleFactor", 1);
    GLuint objTextures[2];
    gl->glGenTextures(2, objTextures);
    gl->glActiveTexture(GL_TEXTURE1);
    gl->glBindTexture(GL_TEXTURE_2D, objTextures[0]);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    gl->glActiveTexture(GL_TEXTURE2);
    gl->glBindTexture(GL_TEXTURE_2D_ARRAY, objTextures[1]);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl->glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    int overlaps = 0;
    for (unsigned char lowerOAM : {2, 4, 6})
    for (unsigned char lowerPriority : {0, 1, 2, 3})
    for (unsigned char lowerAlpha : {0, 128, 255})
    for (float frontAlpha : {0.f, 0.25f, 1.f})
    for (int materials = 0; materials < 4; ++materials)
    for (bool target2 : {false, true})
    for (bool isolated : {false, true})
    {
        gl->glUniform4ui(shader.uniformLocation("uIsolatedAffine"), isolated ? (1u << 4) : 0, 0, 0, 0);
        const bool lowerSemi = (materials & 1) != 0, frontSemi = (materials & 2) != 0;
        const unsigned char artwork[] = {0,192,0,lowerAlpha};
        const unsigned char native[] = {0,192,0,255, static_cast<unsigned char>(lowerSemi),0,0,lowerPriority,
                                        255,0,lowerOAM,0};
        gl->glActiveTexture(GL_TEXTURE1);
        gl->glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, artwork);
        gl->glActiveTexture(GL_TEXTURE2);
        gl->glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 3, GL_RGBA, GL_UNSIGNED_BYTE, native);
        gl->glUniform3i(shader.uniformLocation("TestOrder"), 128 + 4, 2, target2 ? 256 : 0);
        gl->glUniform4i(shader.uniformLocation("TestWinner"), frontSemi ? 2 : 0, 0, 0, 0);
        shader.setUniformValue("TestCoverage",frontAlpha);
        gl->glDrawArrays(GL_TRIANGLES,0,3);
        std::array<float,4> actual;
        gl->glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,actual.data());
        // Lower OBJ must be behind priority 1/OAM 4 and in front of BG priority 2.
        bool admitted = (lowerPriority == 1 && lowerOAM > 4) || lowerPriority == 2;
        float coverage = isolated && admitted ? lowerAlpha / 255.f : 0.f;
        int greenMaterial = lowerSemi && target2 ? 24 : 48;
        int redMaterial = frontSemi && target2 ? 24 : 48;
        auto mix = [](int a, int b, float weight) { return int(std::lround(a + (b-a)*weight)); };
        int green = mix(0, greenMaterial, coverage), blue = mix(48, 48-greenMaterial, coverage);
        Require(actual[0] == mix(0, redMaterial, frontAlpha) && actual[1] == mix(green,0,frontAlpha) &&
                actual[2] == mix(blue,48-redMaterial,frontAlpha), "affine over resolved ordinary OBJ");
        ++overlaps;
    }
    std::printf("%d affine/ordinary OBJ overlap cases passed.\n", overlaps);
    // Two affine sprites over an ordinary sprite. Keep native DS target-2
    // selection independent from the fractional area exposing the next OBJ.
    shader.setUniformValue("TestAffineStack", 1);
    shader.setUniformValue("StackArtwork", 3);
    const GLuint block = gl->glGetUniformBlockIndex(shader.programId(), "ubSpriteConfig");
    gl->glUniformBlockBinding(shader.programId(), block, 3);
    GLuint buffer, atlas;
    gl->glGenBuffers(1, &buffer);
    gl->glBindBufferBase(GL_UNIFORM_BUFFER, 3, buffer);
    std::array<int, 4 + 32*4 + 128*16> oam{};
    oam[4] = oam[7] = 256; // identity transform
    for (int i : {0, 2}) {
        int* sprite = oam.data() + 4 + 32*4 + i*16;
        std::fill(sprite + 4, sprite + 8, 1); // member and bounding box: 1x1
    }
    gl->glGenTextures(1, &atlas);
    gl->glActiveTexture(GL_TEXTURE3);
    gl->glBindTexture(GL_TEXTURE_2D, atlas);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    std::array<float, 129*4> atlasPixels{};
    atlasPixels[0] = atlasPixels[128*4+1] = 192.f/255.f;
    atlasPixels[3] = 0.25f;
    atlasPixels[128*4+3] = 0.5f;
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 129, 1, 0, GL_RGBA, GL_FLOAT, atlasPixels.data());
    const GLint members[] = {0,0,0,65537, 2,0,0,65537};
    gl->glUniform4iv(shader.uniformLocation("uStackSources"), 2, members);
    gl->glUniform4i(shader.uniformLocation("uStackSettings"), 2,1,0,0);
    for (int ordinaryIndex : {1, 2, 3})
    for (bool semi : {false, true})
    for (bool blendBackdrop : {false, true}) {
        const unsigned char artwork[] = {0,0,192,255};
        const unsigned char native[] = {0,0,192,255, 0,0,0,0, 255,0,static_cast<unsigned char>(ordinaryIndex),0};
        gl->glActiveTexture(GL_TEXTURE1);
        gl->glTexSubImage2D(GL_TEXTURE_2D, 0, 0,0, 1,1, GL_RGBA, GL_UNSIGNED_BYTE, artwork);
        gl->glActiveTexture(GL_TEXTURE2);
        gl->glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0,0,0, 1,1,3, GL_RGBA, GL_UNSIGNED_BYTE,native);
        oam[4 + 32*4 + 8] = semi;
        gl->glBufferData(GL_UNIFORM_BUFFER, sizeof(oam), oam.data(), GL_STREAM_DRAW);
        gl->glUniform3i(shader.uniformLocation("TestOrder"), 0,0,blendBackdrop ? (32<<8) : 0);
        gl->glDrawArrays(GL_TRIANGLES,0,3);
        std::array<float,4> actual{};
        gl->glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,actual.data());
        // Red owns 1/4. Green can own half of the remaining 3/4 only
        // when it precedes the opaque blue ordinary sprite in OAM order.
        const float green = ordinaryIndex >= 2 ? 18.f : 0.f;
        // When index 2 is also present on the ordinary surface it represents
        // the same green OAM member. Its uncovered area reveals the backdrop.
        const float blue = ordinaryIndex == 2 ? 0.f : 36.f - green;
        Require(actual == std::array<float,4>{semi && blendBackdrop ? 6.f : 12.f,green,blue,1.f},
                "two affine sprites over ordinary OBJ");
    }
    gl->glDeleteBuffers(1,&buffer);
    gl->glDeleteTextures(1,&atlas);
    gl->glDeleteTextures(2, objTextures);
    gl->glDeleteTextures(2,textures); gl->glDeleteFramebuffers(1,&fb); gl->glDeleteVertexArrays(1,&vao);
    std::printf("%d enhanced BG sampling cases passed.\n",cases);
}
