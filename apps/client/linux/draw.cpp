#include "draw.hpp"

#include <SDL3/SDL.h>
#include <GL/gl.h>
#include <GL/glu.h>
#include <glm/gtc/type_ptr.hpp>
#include <stdexcept>
#include <memory>

using namespace av::sim;

namespace {

void draw_shape(const HitShape& shape, GLUquadric* quad)
{
    glPushMatrix();
    glTranslated(shape.center.x, shape.center.y, shape.center.z);
    glMultMatrixd(glm::value_ptr(glm::mat4_cast(shape.orientation)));
    if (shape.kind == HitShapeKind::box) {
        const auto h = shape.halfExtents;
        for (int axis = 0; axis < 3; ++axis) {
            for (int sign : {-1, 1}) {
                glBegin(GL_QUADS);
                for (auto corner : {0, 1, 3, 2}) {
                    Vec3 p{};
                    p[axis] = sign * h[axis];
                    p[(axis+1)%3] = (corner & 1 ? 1 : -1) * h[(axis+1)%3];
                    p[(axis+2)%3] = (corner & 2 ? 1 : -1) * h[(axis+2)%3];
                    glVertex3dv(glm::value_ptr(p));
                }
                glEnd();
            }
        }
    } else {
        if (shape.kind == HitShapeKind::capsule) {
            glRotated(-90, 1, 0, 0);
            glTranslated(0, 0, -shape.halfLength);
            gluSphere(quad, shape.radius, 16, 10);
            gluCylinder(quad, shape.radius, shape.radius, 2 * shape.halfLength, 16, 1);
            glTranslated(0, 0, 2 * shape.halfLength);
        }
        gluSphere(quad, shape.radius, 16, 10);
    }
    glPopMatrix();
}

}

void draw_round(SDL_Window* window, const DrillRound& round, const DrillBodies& bodies,
                std::span<const Triangle> arena, ViewAngles view)
{
    int w, h;
    if (!SDL_GetWindowSizeInPixels(window, &w, &h) || w <= 0 || h <= 0) return;
    glViewport(0, 0, w, h);
    glClearColor(.188f, .235f, .282f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    const double halfWidth = .05 * std::tan(glm::radians(103.0 / 2));
    const double halfHeight = halfWidth * h / w;
    glFrustum(-halfWidth, halfWidth, -halfHeight, halfHeight, .05, 300);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glRotated(-glm::degrees(view.pitch), 1, 0, 0);
    glRotated(-glm::degrees(view.yaw), 0, 1, 0);
    const auto eye = round.pose().eye;
    glTranslated(-eye.x, -eye.y, -eye.z);
    glBegin(GL_TRIANGLES);
    for (const auto& t : arena) {
        const auto n = glm::cross(t[1]-t[0], t[2]-t[0]);
        const float light = glm::length(n) > 0 ? .7f + .3f * glm::normalize(n).y : .7f;
        glColor3f(.32f * light, .41f * light, .48f * light);
        for (const auto& v : t) glVertex3fv(glm::value_ptr(v));
    }
    glEnd();
    static const std::unique_ptr<GLUquadric, decltype(&gluDeleteQuadric)> quad(gluNewQuadric(), gluDeleteQuadric);
    if (!quad) throw std::runtime_error("Unable to allocate target geometry");
    DrillBodies::Shapes shapes;
    for (const auto& bot : round.bots()) {
        if (!bot.visible || !bot.alive || !bot.body) continue;
        for (const auto& shape : bodies.place(*bot.body, bot_pose(bot), shapes)) {
            glColor3f(1, shape.zone == HitZone::head ? .76f : .45f, .24f);
            draw_shape(shape, quad.get());
        }
    }
    glDisable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-w*.5, w*.5, -h*.5, h*.5, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glColor3f(.7f, 1, .84f);
    glRecti(-6, -1, -2, 1);
    glRecti(2, -1, 6, 1);
    glRecti(-1, -6, 1, -2);
    glRecti(-1, 2, 1, 6);
}
