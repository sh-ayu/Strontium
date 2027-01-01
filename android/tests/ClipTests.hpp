#pragma once
#include "Decisions.hpp"

namespace mobile {
inline bool clipTests() {
    Camera camera{};
    auto &p = camera.matrices.projection;
    p[0]=p[5]=1;
    p[11]=-1;
    auto &v = camera.matrices.view;
    v[0]=v[5]=v[10]=v[15]=1;
    camera.prepareClip(true);
    sr::Box edge{{1.1,-.2,-1},{2,.2,-.5}};
    if (!camera.fastClip || camera.planes.classify(camera.eye,edge).has_value()) return false;
    if (camera.excludes(edge) != outside(camera.matrices,camera.eye,edge)) return false;
    for (int rotation=0; rotation<12; ++rotation) {
        float t = .43f*rotation;
        v[0]=v[10]=std::cos(t);
        v[2]=std::sin(t);
        v[8]=-v[2];
        v[12]=.125f;
        p[8]=.037f;
        p[9]=-.025f;
        p[0]=1.7f;
        p[5]=.93f;
        camera.eye = {31000000.25,65.5,-29000000.75};
        camera.prepareClip(true);
        if (!camera.fastClip) return false;
        auto e = camera.eye;
        for (int x=-9;x<=9;++x) for (int y=-6;y<=6;++y) for (int z=-9;z<=9;++z) {
            sr::Box box{{e.x+x,e.y+y,e.z+z},{e.x+x+.8,e.y+y+1.7,e.z+z+.6}};
            if (camera.excludesValidated(box) != outside(camera.matrices,e,box)) return false;
        }
    }
    camera.prepareClip(false);
    if (camera.fastClip) return false;
    p[8]=129;
    camera.prepareClip(true);
    if (camera.fastClip) return false;
    p[8]=0;
    camera.inverseOnly=true;
    camera.prepareClip(true);
    return !camera.fastClip;
}
} // namespace mobile
