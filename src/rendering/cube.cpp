// SPDX-License-Identifier: GPL-3.0-or-later
#include "cube.h"
#include "render_layers.h"
#include "theme.h"
#include <QOpenGLFramebufferObject>
#include <QScopedValueRollback>
#include <QJsonDocument>
#include <QLabel>
#include <QTextLayout>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QPainter>
#include <QWheelEvent>
#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <numeric>
namespace nova {
struct Vertex {
    float x, y, z, u, v, nx, ny, nz, shade, worldShade;
};
namespace {
using Lights = std::array<QVector3D, 2>;
const Lights &previewLights(bool gui, mc::GuiLight guiLight) {
    static const Lights level{QVector3D(.2f, 1.f, -.7f).normalized(),
                              QVector3D(-.2f, 1.f, .7f).normalized()};
    // Lighting's GUI matrices expressed in the preview's Y-up coordinates.
    static const auto guiLights = [](bool side) -> Lights {
        QMatrix4x4 pose;
        if (side) {
            pose.rotate(62, 0, 1, 0);
            pose.rotate(185.5f, 1, 0, 0);
        } else {
            pose.scale(1, -1, 1);
        }
        pose.rotate(-22.5f, 0, 1, 0);
        pose.rotate(135, 1, 0, 0);
        return {pose.mapVector(level[0]), pose.mapVector(level[1])};
    };
    static const Lights front = guiLights(false), side = guiLights(true);
    return !gui ? level : guiLight == mc::GuiLight::Front ? front : side;
}
Vertex lineVertex(QVector3D p) { return Vertex{p.x(), p.y(), p.z(), 0, 0, 0, 0, 1, 0, 1}; }
// Ground grid (0..35), axes (36..41), block bounds reference (42..65) and the GUI slot
// square (66..73). Static, so it is uploaded once with the program.
QVector<Vertex> guideVertices() {
    QVector<Vertex> guides;
    for (int i = -4; i <= 4; ++i) {
        guides << lineVertex({float(i), -1, -4}) << lineVertex({float(i), -1, 4})
               << lineVertex({-4, -1, float(i)}) << lineVertex({4, -1, float(i)});
    }
    for (const auto &axis : {QVector3D(1.5, 0, 0), QVector3D(0, 1.5, 0), QVector3D(0, 0, 1.5)})
        guides << lineVertex({0, 0, 0}) << lineVertex(axis);
    // Context references (mesh units, one block = 2): untransformed block bounds, then
    // the 16 px GUI slot square in the view plane.
    for (int axis = 0; axis < 3; ++axis)
        for (int a : {-1, 1})
            for (int b : {-1, 1}) {
                QVector3D from, to;
                from[axis] = -1;
                to[axis] = 1;
                from[(axis + 1) % 3] = to[(axis + 1) % 3] = float(a);
                from[(axis + 2) % 3] = to[(axis + 2) % 3] = float(b);
                guides << lineVertex(from) << lineVertex(to);
            }
    const QVector3D slot[] = {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}};
    for (int i = 0; i < 4; ++i)
        guides << lineVertex(slot[i]) << lineVertex(slot[(i + 1) % 4]);
    return guides;
}
QRect guiClipRect(const QRect &slot, bool oversized, const mc::Mesh &mesh) {
    const auto span = (mesh.maximum - mesh.minimum) * 8;
    const int width = int(std::ceil(span.x())), height = int(std::ceil(span.y()));
    if (!oversized || (width <= 16 && height <= 16))
        return slot;
    const auto center = slot.topLeft() + QPoint(slot.width() / 2, slot.height() / 2);
    const int scale = slot.width() / 16;
    return {center.x() + int(std::floor(mesh.minimum.x() * 8)) * scale,
            center.y() + (int(std::floor(mesh.maximum.y() * 8)) - height) * scale,
            width * scale, height * scale};
}
} // namespace
Cube::Cube(Metrics *m, QWidget *p) : QOpenGLWidget(p), metrics(m) {
    setMinimumSize(200, 150);
    setFocusPolicy(Qt::StrongFocus);
    mc::Model model;
    model.valid = true;
    model.version = "26.1";
    model.resolved =
        QJsonDocument::fromJson(
            R"json({"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"north":{"texture":"nova:active"},"south":{"texture":"nova:active"},"west":{"texture":"nova:active"},"east":{"texture":"nova:active"},"up":{"texture":"nova:active"},"down":{"texture":"nova:active"}}}]})json")
            .object();
    genericMesh = mc::mesh(model);
    updateEmptyState(); // nothing is open yet
}
Cube::~Cube() {
    cleanup();
    if (context())
        disconnect(context(), nullptr, this, nullptr);
}
void Cube::cleanup() {
    if (!context())
        return;
    makeCurrent();
    captureTargets.clear();
    buffer.destroy();
    lineBuffer.destroy();
    guideBuffer.destroy();
    if (texture)
        glDeleteTextures(1, &texture);
    for (auto t : materialTextures) {
        glDeleteTextures(1, &t);
        metrics->count("material_texture_releases", 1);
    }
    materialTextures.clear();
    materialSizes.clear();
    materialCacheKeys.clear();
    dirtyMaterials.clear();
    program.reset();
    texture = 0;
    textureSize = {};
    geometryDirty = materialsDirty = fullUpload = true;
    doneCurrent();
}
void Cube::setDocument(std::shared_ptr<Document> doc) {
    if (doc == document) {
        if (document && !document->dirty.isEmpty())
            update();
        return;
    }
    document = std::move(doc);
    playbackPreview = {};
    fullUpload = true;
    updateEmptyState();
    if (!document && texture && context() && context()->isValid()) {
        makeCurrent();
        glDeleteTextures(1, &texture);
        texture = 0;
        textureSize = {};
        metrics->count("texture_releases", 1);
        doneCurrent();
    }
    update();
}
void Cube::setModel(std::shared_ptr<const mc::Mesh> mesh, const QString &editable,
                    const QMap<QString, QImage> &materials) {
    if (modelMesh == mesh && activeTexture == editable)
        return;
    geometryDirty = modelMesh != mesh || geometryDirty;
    // Geometry edits rebuild the mesh even when it still uses the same images.
    // Retain existing uploads for identical pixels and keep the fallback image.
    const auto fallback = materialImages.value(QString{});
    bool materialSetChanged = materialImages.size() - (fallback.isNull() ? 0 : 1) != materials.size();
    for (auto it = materials.cbegin(); it != materials.cend(); ++it) {
        const auto previous = materialImages.constFind(it.key());
        if (previous == materialImages.cend()) {
            materialSetChanged = true;
            dirtyMaterials.insert(it.key());
        } else if (previous->cacheKey() != it->cacheKey())
            dirtyMaterials.insert(it.key());
    }
    materialsDirty = materialsDirty || materialSetChanged;
    modelMesh = std::move(mesh);
    activeTexture = editable;
    materialImages = materials;
    if (!fallback.isNull())
        materialImages.insert(QString{}, fallback);
    selectedFace = -1;
    updateEmptyState();
    update();
}
void Cube::updateEmptyState() {
    const bool empty = !document && !modelMesh;
    if (!emptyLabel) {
        emptyLabel = ui::emptyState("Open a texture or model to preview it in 3D", this, "cube");
        emptyLabel->setObjectName("previewEmpty");
        emptyLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    emptyLabel->setGeometry(rect());
    emptyLabel->setVisible(empty);
}
// The notice is a child label over the GL view rather than QPainter output in paintGL:
// painter output there reached only grabFramebuffer(), never the on-screen widget.
void Cube::setNotice(const QString &text, const QString &compact) {
    if (noticeText == text && compactNotice == compact)
        return;
    // The view's own tooltip carries the full notice (the banner lets the mouse through so
    // orbiting works); keep any other tooltip, such as a shader log, untouched.
    if (toolTip() == noticeText)
        setToolTip(text);
    noticeText = text;
    compactNotice = compact;
    setAccessibleDescription(text);
    if (!noticeLabel) {
        noticeLabel = new QLabel(this);
        noticeLabel->setObjectName("previewNotice");
        noticeLabel->setWordWrap(false); // placeNotice() wraps within the line budget
        noticeLabel->setTextFormat(Qt::PlainText);
        noticeLabel->setAttribute(Qt::WA_TransparentForMouseEvents); // orbiting still works under it
        noticeLabel->setProperty("role", "notice"); // tinted warning banner from the theme
        // Padding lives on the label so placeNotice() budgets the same frame with or
        // without the application stylesheet.
        noticeLabel->setContentsMargins(ui::SpaceL, ui::SpaceS, ui::SpaceL, ui::SpaceS);
    }
    noticeLabel->setAccessibleName(text);
    noticeLabel->setVisible(!text.isEmpty());
    placeNotice();
}
QStringList Cube::noticeLines(const QString &text, const QFont &font, int width, int maxLines) {
    const QFontMetrics metrics(font);
    width = std::max(1, width);
    QStringList lines;
    const auto paragraphs = text.split('\n');
    for (int p = 0; p < paragraphs.size(); ++p) {
        const auto &paragraph = paragraphs[p];
        QTextLayout layout(paragraph, font);
        QTextOption option;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        layout.setTextOption(option);
        layout.beginLayout();
        for (auto line = layout.createLine(); line.isValid(); line = layout.createLine()) {
            line.setLineWidth(width);
            if (int(lines.size()) == maxLines - 1) {
                // Last line in the budget: the rest of this paragraph and any later ones.
                QString rest = paragraph.mid(line.textStart());
                for (int q = p + 1; q < paragraphs.size(); ++q)
                    rest += ' ' + paragraphs[q];
                lines << metrics.elidedText(rest.simplified(), Qt::ElideRight, width);
                layout.endLayout();
                return lines;
            }
            lines << paragraph.mid(line.textStart(), line.textLength()).trimmed();
        }
        layout.endLayout();
    }
    return lines;
}
void Cube::placeNotice() {
    if (!noticeLabel || noticeText.isEmpty())
        return;
    const int width = std::max(80, this->width() - 2 * ui::SpaceL);
    // The label's own frame (style sheet padding and borders), measured on one character.
    const QFontMetrics metrics(noticeLabel->font());
    noticeLabel->setText("M");
    const QSize frame = noticeLabel->sizeHint() - QSize(metrics.horizontalAdvance('M'), metrics.lineSpacing());
    const int lineHeight = metrics.lineSpacing();
    // At most a quarter of the view (at least one line), and never more than four lines.
    const int budget = std::clamp(int((height() * NoticeMaxShare - frame.height()) / lineHeight), 1, 4);
    const int textWidth = width - frame.width() - 2;
    auto display = noticeLines(noticeText, noticeLabel->font(), textWidth, budget).join('\n');
    const bool shortened = QString(display).remove('\n').remove(' ') != QString(noticeText).remove('\n').remove(' ');
    // In a shallow dock, the reason can crowd out what the preview actually shows.
    // The full notice remains available to screen readers and in the tooltip.
    if (budget == 1 && shortened && !compactNotice.isEmpty())
        display = metrics.elidedText(compactNotice, Qt::ElideRight, textWidth);
    noticeLabel->setText(display);
    noticeLabel->setProperty("elided", shortened);
    noticeLabel->setGeometry(ui::SpaceL, ui::SpaceL, width, noticeLabel->sizeHint().height());
    noticeLabel->raise();
    if (toolTip().isEmpty())
        setToolTip(noticeText);
}
void Cube::changeEvent(QEvent *event) {
    QOpenGLWidget::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
        placeNotice();
}
void Cube::resizeEvent(QResizeEvent *event) {
    QOpenGLWidget::resizeEvent(event);
    placeNotice();
    updateEmptyState();
}
void Cube::setMaterialImage(const QString &asset, const QImage &image) {
    if (image.isNull() || materialImages.value(asset).cacheKey() == image.cacheKey())
        return;
    materialImages[asset] = image;
    dirtyMaterials.insert(asset);
    update();
}
void Cube::showEvent(QShowEvent *event) {
    QOpenGLWidget::showEvent(event);
    emit visibilityChanged(true);
}
void Cube::hideEvent(QHideEvent *event) {
    emit visibilityChanged(false);
    QOpenGLWidget::hideEvent(event);
}
void Cube::resetView() {
    pitch = 25;
    yaw = 38;
    cameraPan = {};
    fitModel();
}
void Cube::setContextFraming(bool enabled, bool frontView) {
    contextFraming = enabled;
    if (enabled) {
        // Fixed camera: a one-block reference fills a constant share of the view and the
        // model is not re-centred, so display scale and translation stay visible.
        // GUI items are drawn facing the viewer; other contexts use a 3/4 view so the
        // block reference reads as a cube.
        pitch = frontView ? 0.f : 25.f;
        yaw = frontView ? 0.f : 38.f;
        cameraPan = {};
        scale = 1;
    }
    update();
}
void Cube::fitModel() {
    if (contextFraming) {
        scale = 1;
        cameraPan = {};
        update();
        return;
    }
    float span = (scene().maximum - scene().minimum).length();
    float factor = 3.4641f;
    if (perspective) {
        const float aspect = float(width()) / float(std::max(1, height()));
        const float halfAngle = std::atan(std::tan(.34906585f) * std::min(1.f, aspect));
        factor = 12 * std::sin(halfAngle) / 1.1f;
    }
    scale = span > .001f ? std::clamp(factor / span, .05f, 8.f) : 1.f;
    cameraPan = {};
    update();
}
QRect Cube::guiSlot(const QSize &viewport) const {
    const int limit = std::min(viewport.width(), viewport.height());
    const int side = inventoryCapture ? limit : 16 * std::max(1, limit / 32);
    return {(viewport.width() - side) / 2, (viewport.height() - side + 1) / 2, side, side};
}
QMatrix4x4 Cube::matrix(bool model) const {
    QMatrix4x4 projection, view;
    const auto viewport = captureSize ? QSize(captureSize, captureSize)
                                     : size() * devicePixelRatioF();
    const float aspect = float(viewport.width()) / float(std::max(1, viewport.height()));
    if (previewContext == "gui") {
        const auto slot = guiSlot(viewport);
        const float unit = 2.f / slot.width();
        // In centred, Y-up mesh coordinates the 16, -16, 16 pose maps one unit to 8 px.
        projection.ortho(-slot.x() * unit - 1, (viewport.width() - slot.x()) * unit - 1,
                         -slot.y() * unit - 1, (viewport.height() - slot.y()) * unit - 1,
                         -125.f, 125.f);
        return projection;
    }
    if (previewContext.startsWith("firstperson_")) {
        // The neutral 70-degree held-item camera, with room for a 16:9 reference view.
        const float halfWidth = .05f * .70020754f * std::max(aspect, 16.f / 9);
        const float halfHeight = halfWidth / aspect;
        projection.frustum(-halfWidth, halfWidth, -halfHeight, halfHeight, .05f, 200.f);
        return model ? projection * contextTransform : projection;
    }
    if (perspective) {
        projection.perspective(40.f, aspect, .05f, 200.f);
        view.translate(float(cameraPan.x()), float(cameraPan.y()), -6.f / scale);
    } else {
        float x = 2.2f * std::max(1.f, aspect) / scale,
              y = 2.2f * std::max(1.f, 1.f / aspect) / scale;
        projection.ortho(-x, x, -y, y, -100.f, 100.f);
        view.translate(float(cameraPan.x()), float(cameraPan.y()), 0);
    }
    view.rotate(pitch, 1, 0, 0);
    view.rotate(yaw, 0, 1, 0);
    const auto center = contextFraming || !previewContext.isEmpty()
                            ? QVector3D() : (scene().minimum + scene().maximum) / 2;
    view.translate(-center);
    if (model)
        view *= contextTransform;
    return projection * view;
}
QImage Cube::captureModel(bool comparison) {
    return captureFrame(256, comparison, false);
}
QImage Cube::captureInventoryIcon(int scale) {
    if (scale < 1 || scale > 16 || previewContext != "gui")
        return {};
    return captureFrame(16 * scale, false, true);
}
QImage Cube::captureFrame(int size, bool comparison, bool inventory) {
    if (!isValid() || !modelMesh || modelMesh->faces.isEmpty() || !program || !program->isLinked())
        return {};
    makeCurrent();
    QImage pixels;
    {
        auto &target = captureTargets[size];
        if (!target) {
            // A handful of sizes at most (icons, the comparison view); never an unbounded set.
            if (captureTargets.size() > 4) {
                for (auto it = captureTargets.begin(); it != captureTargets.end();)
                    it = it->first == size ? std::next(it) : captureTargets.erase(it);
            }
            target = std::make_unique<QOpenGLFramebufferObject>(
                size, size, QOpenGLFramebufferObject::CombinedDepthStencil);
        }
        if (!target->isValid()) { // not worth keeping; the next capture tries again
            captureTargets.erase(size);
            doneCurrent();
            return {};
        }
        auto &framebuffer = *target;
        if (framebuffer.bind()) {
            GLint viewport[4];
            glGetIntegerv(GL_VIEWPORT, viewport);
            glViewport(0, 0, size, size);
            QScopedValueRollback frameSize(captureSize, size);
            QScopedValueRollback icon(inventoryCapture, inventory);
            QScopedValueRollback context(previewContext, comparison ? QString{} : previewContext);
            // Use the same block-centred camera and scale for both revisions.
            QScopedValueRollback fixed(contextFraming, comparison || contextFraming);
            QScopedValueRollback rotation(contextTransform, comparison ? QMatrix4x4{} : contextTransform);
            QScopedValueRollback pan(cameraPan, comparison ? QPointF{} : cameraPan);
            QScopedValueRollback viewPitch(pitch, comparison ? 25.f : pitch);
            QScopedValueRollback viewYaw(yaw, comparison ? 38.f : yaw);
            QScopedValueRollback zoom(scale, comparison ? .72f : scale);
            QScopedValueRollback projection(perspective, !comparison && perspective);
            QScopedValueRollback selection(selectedFace, comparison ? -1 : selectedFace);
            QScopedValueRollback guide(referenceFrame, comparison ? 0 : referenceFrame);
            paintGL();
            pixels = framebuffer.toImage();
            glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
            glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        }
    }
    doneCurrent();
    return pixels;
}
void Cube::uploadGeometry() {
    QVector<Vertex> vertices;
    vertices.reserve(scene().faces.size() * 6);
    for (const auto &f : scene().faces)
        for (int i : {0, 1, 2, 0, 2, 3}) {
            const auto p = f.points[i];
            const auto uv = f.uv[i];
            const auto n = f.lightNormal;
            vertices << Vertex{
                p.x(), p.y(), p.z(), uv.x(), uv.y(), n.x(), n.y(), n.z(), f.shade ? 1.f : 0.f,
                f.overworldShade() * f.ambientShade[i]};
        }
    QVector<Vertex> edges;
    edges.reserve(scene().faces.size() * 10);
    for (const auto &f : scene().faces)
        for (int i : {0, 1, 1, 2, 2, 3, 3, 0, 0, 2})
            edges << lineVertex(f.points[i]);
    lineBuffer.bind();
    lineBuffer.allocate(edges.constData(), int(edges.size() * sizeof(Vertex)));
    lineBuffer.release();
    buffer.bind();
    buffer.allocate(vertices.constData(), int(vertices.size() * sizeof(Vertex)));
    buffer.release();
    vertexCount = int(vertices.size());
    geometryDirty = false;
    metrics->count("model_geometry_uploads", 1);
}
void Cube::initializeGL() {
    QElapsedTimer timer;
    timer.start();
    initializeOpenGLFunctions();
    connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, &Cube::cleanup,
            Qt::DirectConnection);
    metrics->environment["gpu"] =
        QString::fromLatin1(reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
    metrics->environment["backend"] =
        QString::fromLatin1(reinterpret_cast<const char *>(glGetString(GL_VERSION)));
    program = std::make_unique<QOpenGLShaderProgram>();
    bool ok = program->addShaderFromSourceCode(
        QOpenGLShader::Vertex,
        "attribute vec3 position; attribute vec2 texcoord; attribute vec3 normal; attribute float "
        "shade; attribute float worldShade;"
        "uniform mat4 mvp; uniform vec3 direction; uniform float ambient; uniform float neutral;"
        "uniform vec3 light0; uniform vec3 light1; uniform int lightingMode; uniform float uvOrigin;"
        "varying vec2 uv; varying float light; varying float backLight; void main(){"
        "gl_Position=mvp*vec4(position,1.0);uv=texcoord+vec2(uvOrigin);"
        "backLight=0.0;"
        "if(lightingMode==2){"
        "float studio=ambient+(1.0-ambient)*max(dot(normal,normalize(direction)),0.0);"
        "light=mix(1.0,studio,shade*(1.0-neutral));"
        "}else if(lightingMode==1){light=worldShade;}"
        "else{float diffuse=max(dot(normal,light0),0.0)+max(dot(normal,light1),0.0);"
        "light=min(1.0,0.4+0.6*diffuse);"
        "float backDiffuse=max(dot(-normal,light0),0.0)+max(dot(-normal,light1),0.0);"
        "backLight=min(1.0,0.4+0.6*backDiffuse);}}");
    ok = ok &&
         program->addShaderFromSourceCode(
             QOpenGLShader::Fragment,
             "uniform sampler2D tex; uniform float solid; uniform vec4 solidColor; uniform vec3 "
             "tintColor; uniform float alphaCutoff; uniform bool textureAlpha; uniform bool twoSided;"
             "uniform float uvOrigin;"
             "varying vec2 uv; varying float light; varying float backLight;"
             "void main(){if(solid>0.5){gl_FragColor=solidColor;return;}vec4 "
             "c=texture2D(tex,uv-vec2(uvOrigin));"
             "if(c.a<alphaCutoff) discard;"
             "float shade=twoSided&&!gl_FrontFacing?backLight:light;"
             "gl_FragColor=vec4(c.rgb*tintColor*shade,textureAlpha?c.a:1.0);}");
    if (!ok || !program->link() || !buffer.create() || !lineBuffer.create() ||
        !guideBuffer.create()) {
        setToolTip(program->log());
        return;
    }
    loc.position = program->attributeLocation("position");
    loc.texcoord = program->attributeLocation("texcoord");
    loc.normal = program->attributeLocation("normal");
    loc.shade = program->attributeLocation("shade");
    loc.worldShade = program->attributeLocation("worldShade");
    loc.mvp = program->uniformLocation("mvp");
    loc.tex = program->uniformLocation("tex");
    loc.solid = program->uniformLocation("solid");
    loc.direction = program->uniformLocation("direction");
    loc.ambient = program->uniformLocation("ambient");
    loc.neutral = program->uniformLocation("neutral");
    loc.light0 = program->uniformLocation("light0");
    loc.light1 = program->uniformLocation("light1");
    loc.lightingMode = program->uniformLocation("lightingMode");
    loc.twoSided = program->uniformLocation("twoSided");
    loc.alphaCutoff = program->uniformLocation("alphaCutoff");
    loc.uvOrigin = program->uniformLocation("uvOrigin");
    loc.textureAlpha = program->uniformLocation("textureAlpha");
    loc.tintColor = program->uniformLocation("tintColor");
    loc.solidColor = program->uniformLocation("solidColor");
    // The guide lines never change: upload them once.
    const auto guides = guideVertices();
    guideBuffer.bind();
    guideBuffer.allocate(guides.constData(), int(guides.size() * sizeof(Vertex)));
    guideBuffer.release();
    geometryDirty = materialsDirty = fullUpload = true;
    metrics->record("opengl_initialize", timer);
}
void Cube::classifyFaces() {
    const auto blockLayer = mc::blockRenderLayer(previewBlock);
    const auto blockItemLayer = mc::itemRenderLayer(previewBlock, false);
    const auto &faces = scene().faces;
    passes.clear();
    passes.reserve(faces.size());
    for (const auto &face : faces) {
        const auto sprite = mc::Location::fromAsset(face.texture, "textures").section(':', 1);
        const bool blockSprite = sprite.startsWith("block/");
        auto layer = blockItemLayer;
        if (face.forceTranslucent || face.entityLayer == mc::EntityLayer::Overlay)
            layer = mc::RenderLayer::Translucent;
        else if (face.entityLayer == mc::EntityLayer::Solid)
            layer = mc::RenderLayer::Solid;
        else if (face.entityLayer != mc::EntityLayer::None)
            layer = mc::RenderLayer::Cutout;
        else if (placedBlock)
            layer = blockLayer;
        else if ((face.generatedLayer >= 0 && !blockSprite) ||
                 (modelMesh && sprite.startsWith("item/")))
            layer = mc::RenderLayer::Translucent;
        passes << FacePass{blockSprite,
                           layer == mc::RenderLayer::Translucent || layer == mc::RenderLayer::Tripwire,
                           face.entityLayer == mc::EntityLayer::Overlay ||
                                   face.entityLayer == mc::EntityLayer::Solid
                               ? 0.f
                               : mc::alphaCutoff(layer, placedBlock)};
    }
    passOwner = modelMesh;
    passScene = &scene();
    passBlock = previewBlock;
    passPlaced = placedBlock;
}
void Cube::paintGL() {
    QElapsedTimer timer;
    timer.start();
    // Models read against the same surround as textures.
    const QColor clear = ui::current().canvas;
    if (inventoryCapture)
        glClearColor(0, 0, 0, 0);
    else
        glClearColor(clear.redF(), clear.greenF(), clear.blueF(), 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if ((!document && !modelMesh) || !program || !program->isLinked() || !buffer.isCreated()) {
        QPainter p(this);
        p.setPen(ui::current().muted);
        p.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap,
                   document ? "3D preview unavailable. Your texture remains editable."
                            : "Open a texture or model to preview it in 3D");
        return;
    }
    if (geometryDirty)
        uploadGeometry();
    auto sampling = [this] {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    if (materialsDirty) {
        for (auto it = materialTextures.begin(); it != materialTextures.end();) {
            if (!it.key().isEmpty() && !materialImages.contains(it.key())) {
                auto t = it.value();
                glDeleteTextures(1, &t);
                materialSizes.remove(it.key());
                materialCacheKeys.remove(it.key());
                it = materialTextures.erase(it);
                metrics->count("material_texture_releases", 1);
            } else
                ++it;
        }
        static const QImage missing = [] {
            QImage image(16, 16, QImage::Format_RGBA8888);
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x)
                    image.setPixelColor(x, y, (x < 8) != (y < 8) ? QColor(248, 0, 248) : Qt::black);
            return image;
        }();
        materialImages[QString()] = missing;
        // Uploaded textures stay as they are when their image cache key still matches;
        // missing or replaced textures are queued for upload.
        for (auto i = materialImages.cbegin(); i != materialImages.cend(); ++i)
            if (!materialTextures.contains(i.key()) || materialCacheKeys.value(i.key()) != i->cacheKey())
                dirtyMaterials.insert(i.key());
        materialsDirty = false;
    }
    if (!dirtyMaterials.isEmpty()) {
        const auto pending = dirtyMaterials;
        dirtyMaterials.clear();
        for (const auto &key : pending) {
            auto it = materialImages.constFind(key);
            if (it == materialImages.cend())
                continue;
            if (it->isNull())
                continue;
            GLuint t;
            t = materialTextures.value(it.key());
            if (!t) {
                glGenTextures(1, &t);
                metrics->count("material_texture_allocations", 1);
            }
            glBindTexture(GL_TEXTURE_2D, t);
            sampling();
            const auto image = it->convertToFormat(QImage::Format_RGBA8888);
            if (materialSizes.value(it.key()) != image.size()) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, image.width(), image.height(), 0, GL_RGBA,
                             GL_UNSIGNED_BYTE, image.constBits());
                materialSizes[it.key()] = image.size();
            } else
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, image.width(), image.height(), GL_RGBA,
                                GL_UNSIGNED_BYTE, image.constBits());
            metrics->count("material_texture_uploads", 1);
            materialTextures[it.key()] = t;
            materialCacheKeys[it.key()] = it->cacheKey();
        }
    }
    if (document) {
        if (!texture) {
            glGenTextures(1, &texture);
            metrics->count("texture_allocations", 1);
        }
        glBindTexture(GL_TEXTURE_2D, texture);
        sampling();
        const auto &displayed = playbackPreview.isNull() ? document->image : playbackPreview;
        if (fullUpload || textureSize != displayed.size()) {
            const bool allocate = textureSize != displayed.size();
            textureSize = displayed.size();
            if (allocate)
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, textureSize.width(), textureSize.height(),
                             0, GL_RGBA, GL_UNSIGNED_BYTE, displayed.constBits());
            else
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, textureSize.width(), textureSize.height(),
                                GL_RGBA, GL_UNSIGNED_BYTE, displayed.constBits());
            metrics->count("full_uploads", 1);
            metrics->count("upload_bytes", displayed.sizeInBytes());
            fullUpload = false;
            document->dirty = {};
        } else if (playbackPreview.isNull() && !document->dirty.isEmpty()) {
            auto r = document->dirty.intersected(document->image.rect());
            const auto &image = document->image;
            // Unpack the patch in place when the context supports a row length (desktop GL, ES 3).
            const bool inPlace = !r.isEmpty() && image.format() == QImage::Format_RGBA8888 &&
                                 (!context()->isOpenGLES() || context()->format().majorVersion() >= 3);
            if (inPlace) {
                glPixelStorei(GL_UNPACK_ROW_LENGTH, int(image.bytesPerLine() / 4));
                glTexSubImage2D(GL_TEXTURE_2D, 0, r.x(), r.y(), r.width(), r.height(), GL_RGBA,
                                GL_UNSIGNED_BYTE, image.constScanLine(r.y()) + r.x() * 4);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                metrics->count("partial_uploads", 1);
                metrics->count("upload_bytes", qint64(r.width()) * r.height() * 4);
            } else {
                auto patch = image.copy(r);
                glTexSubImage2D(GL_TEXTURE_2D, 0, r.x(), r.y(), r.width(), r.height(), GL_RGBA,
                                GL_UNSIGNED_BYTE, patch.constBits());
                metrics->count("partial_uploads", 1);
                metrics->count("upload_bytes", patch.sizeInBytes());
            }
            document->dirty = {};
        }
    }
    auto m = matrix();
    const bool clipToSlot = previewContext == "gui" && !inventoryCapture;
    if (clipToSlot) {
        GLint viewport[4];
        glGetIntegerv(GL_VIEWPORT, viewport);
        const QSize size(viewport[2], viewport[3]);
        const auto slot = guiClipRect(guiSlot(size), oversizedInGui, scene())
                              .intersected(QRect(QPoint(), size));
        glScissor(viewport[0] + slot.x(), viewport[1] + slot.y(), slot.width(), slot.height());
        glEnable(GL_SCISSOR_TEST);
    }
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    program->bind();
    program->setUniformValue(loc.mvp, m);
    program->setUniformValue(loc.tex, 0);
    program->setUniformValue(loc.solid, 0.f);
    program->setUniformValue(loc.direction, lightDirection);
    program->setUniformValue(loc.ambient, std::clamp(ambient, 0.f, 1.f));
    program->setUniformValue(loc.neutral, neutral ? 1.f : 0.f);
    const auto &lights = previewLights(previewContext == "gui", scene().guiLight);
    const auto local = contextTransform.transposed();
    program->setUniformValue(loc.light0, local.mapVector(lights[0]).normalized());
    program->setUniformValue(loc.light1, local.mapVector(lights[1]).normalized());
    program->setUniformValue(loc.lightingMode, studioLighting ? 2 : placedBlock ? 1 : 0);
    buffer.bind();
    auto attribute = [&](int location, int offset, int count) {
        program->enableAttributeArray(location);
        program->setAttributeBuffer(location, GL_FLOAT, offset * sizeof(float), count, sizeof(Vertex));
    };
    attribute(loc.position, 0, 3);
    attribute(loc.texcoord, 3, 2);
    attribute(loc.normal, 5, 3);
    attribute(loc.shade, 8, 1);
    attribute(loc.worldShade, 9, 1);
    const auto &faces = scene().faces;
    if (passScene != &scene() || passBlock != previewBlock || passPlaced != placedBlock ||
        passes.size() != faces.size())
        classifyFaces();
    // Faces draw in mesh order, opaque before blended; blended ones back to front. Only a
    // mesh that has blended faces needs sorting (and the depths to sort by).
    QVector<int> order(faces.size());
    std::iota(order.begin(), order.end(), 0);
    const bool anyBlended = std::any_of(passes.cbegin(), passes.cend(),
                                        [](const FacePass &pass) { return pass.blended; });
    if (anyBlended) {
        QVector<float> depths(faces.size());
        for (int i = 0; i < faces.size(); ++i)
            if (passes[i].blended)
                depths[i] = m.map((faces[i].points[0] + faces[i].points[2]) / 2).z();
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            const bool ta = passes[a].blended, tb = passes[b].blended;
            return ta != tb ? !ta : ta && depths[a] > depths[b];
        });
    }
    // GL state as last applied, so unchanged state costs no call; unknown until first set.
    struct Applied {
        bool known = false;
        int twoSided = 0, textureAlpha = 0;
        float cutoff = 0, uvOrigin = 0;
        QRgb color = 0;
        GLuint texture = 0;
    } applied;
    const GLuint missingTexture = materialTextures.value(QString());
    const bool documentTexture = document && !materialPreview;
    bool blend = false;
    bool cull = true, writeDepth = true;
    glDisable(GL_BLEND);
    // Consecutive faces that are adjacent in the vertex buffer and share every piece of
    // state go out as one draw call; the triangles still run in exactly the same order.
    for (int k = 0; k < order.size();) {
        const int first = order[k];
        const auto &f = faces[first];
        const auto &pass = passes[first];
        const bool overlay = f.entityLayer == mc::EntityLayer::Overlay;
        const bool twoSided = overlay || f.entityLayer == mc::EntityLayer::CutoutNoCull;
        if (blend != pass.blended) {
            blend = pass.blended;
            if (blend)
                glEnable(GL_BLEND);
            else
                glDisable(GL_BLEND);
        }
        if (cull == twoSided) {
            cull = !twoSided;
            if (cull)
                glEnable(GL_CULL_FACE);
            else
                glDisable(GL_CULL_FACE);
        }
        if (writeDepth == overlay) {
            writeDepth = !overlay;
            glDepthMask(writeDepth);
        }
        const int twoSidedUniform = int(twoSided && !placedBlock && !studioLighting);
        // Interpolate in atlas coordinates before sampling the standalone texture.
        // A 16 px tile halfway across a 1024 px sheet has an origin of 32 sprite widths.
        // The shader cancels the offset after interpolation, reproducing the atlas rounding.
        const float uvOrigin = inventoryCapture && pass.blockSprite ? 32.f : 0.f;
        // The item atlas keeps the shader's alpha even for passes without blending.
        // Its GUI blit adds the stored RGB to the background weighted by (1 - alpha).
        const int textureAlpha = int(blend || inventoryCapture);
        GLuint t = missingTexture;
        if (documentTexture && (!modelMesh || f.texture == activeTexture))
            t = texture;
        else if (const auto found = materialTextures.constFind(f.texture); found != materialTextures.cend())
            t = *found;
        if (!applied.known || applied.twoSided != twoSidedUniform)
            program->setUniformValue(loc.twoSided, twoSidedUniform);
        if (!applied.known || applied.cutoff != pass.cutoff)
            program->setUniformValue(loc.alphaCutoff, pass.cutoff);
        if (!applied.known || applied.uvOrigin != uvOrigin)
            program->setUniformValue(loc.uvOrigin, uvOrigin);
        if (!applied.known || applied.textureAlpha != textureAlpha)
            program->setUniformValue(loc.textureAlpha, textureAlpha);
        if (!applied.known || applied.color != f.color)
            program->setUniformValue(
                loc.tintColor,
                QVector3D(qRed(f.color) / 255.f, qGreen(f.color) / 255.f, qBlue(f.color) / 255.f));
        if (!applied.known || applied.texture != t)
            glBindTexture(GL_TEXTURE_2D, t);
        applied = {true, twoSidedUniform, textureAlpha, pass.cutoff, uvOrigin, f.color, t};
        int tail = first;
        ++k;
        for (; k < order.size() && order[k] == tail + 1; ++k, ++tail) {
            const auto &next = faces[order[k]];
            const auto &nextPass = passes[order[k]];
            const bool nextOverlay = next.entityLayer == mc::EntityLayer::Overlay;
            const bool nextTwoSided = nextOverlay || next.entityLayer == mc::EntityLayer::CutoutNoCull;
            GLuint nextTexture = missingTexture;
            if (documentTexture && (!modelMesh || next.texture == activeTexture))
                nextTexture = texture;
            else if (const auto found = materialTextures.constFind(next.texture);
                     found != materialTextures.cend())
                nextTexture = *found;
            if (nextPass.blended != pass.blended || nextOverlay != overlay ||
                nextTwoSided != twoSided || nextPass.cutoff != pass.cutoff ||
                (inventoryCapture && nextPass.blockSprite) != (inventoryCapture && pass.blockSprite) ||
                next.color != f.color || nextTexture != t)
                break;
        }
        glDrawArrays(GL_TRIANGLES, first * 6, (tail - first + 1) * 6);
    }
    glDepthMask(GL_TRUE);
    buffer.release();
    if (clipToSlot)
        glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    // Reusable line buffers keep outlines, wireframe and guides in the same GL
    // pipeline. Qt vector overlays were suppressed on the verified Radeon path.
    program->setUniformValue(loc.solid, 1.f);
    auto bindLines = [&](QOpenGLBuffer &lines) {
        lines.bind();
        attribute(loc.position, 0, 3);
        attribute(loc.texcoord, 3, 2);
        attribute(loc.normal, 5, 3);
        attribute(loc.shade, 8, 1);
        attribute(loc.worldShade, 9, 1);
    };
    bindLines(lineBuffer);
    if (!inventoryCapture && (wireframe || outlines || selectedFace >= 0))
        for (int i = 0; i < faces.size(); ++i)
            if (wireframe || outlines || i == selectedFace) {
                program->setUniformValue(loc.solidColor, i == selectedFace
                                                             ? QVector4D(1, .82f, .31f, 1)
                                                             : QVector4D(.76f, .8f, .94f, .6f));
                glLineWidth(i == selectedFace ? 2.f : 1.f);
                glDrawArrays(GL_LINES, i * 10, wireframe ? 10 : 8);
            }
    lineBuffer.release();
    bindLines(guideBuffer);
    program->setUniformValue(loc.mvp, matrix(false));
    if (!inventoryCapture && groundGrid) {
        program->setUniformValue(loc.solidColor, QVector4D(.32f, .34f, .4f, .4f));
        glLineWidth(1);
        glDrawArrays(GL_LINES, 0, 36);
    }
    if (!inventoryCapture && axes) {
        const QVector4D colors[] = {{1, .2f, .2f, 1}, {.2f, 1, .2f, 1}, {.2f, .8f, 1, 1}};
        for (int i = 0; i < 3; ++i) {
            program->setUniformValue(loc.solidColor, colors[i]);
            glLineWidth(2);
            glDrawArrays(GL_LINES, 36 + i * 2, 2);
        }
    }
    if (!inventoryCapture && referenceFrame) {
        program->setUniformValue(loc.solidColor, QVector4D(.95f, .62f, .3f, .7f));
        glLineWidth(1);
        glDrawArrays(GL_LINES, referenceFrame == 2 ? 66 : 42, referenceFrame == 2 ? 8 : 24);
    }
    guideBuffer.release();
    glLineWidth(1);
    program->release();
    // QPainter overlays below share this context: leave no model vertex arrays enabled,
    // or its fills read them and are dropped.
    for (const int location : {loc.position, loc.texcoord, loc.normal, loc.shade, loc.worldShade})
        program->disableAttributeArray(location);
    if (modelMesh && scene().faces.isEmpty()) {
        QPainter p(this);
        p.setPen(Qt::lightGray);
        p.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap,
                   "No supported geometry. See Models / UV diagnostics.");
    }
    metrics->record("preview_submit_cpu", timer);
}
int Cube::faceAt(QPointF position) const {
    if (previewContext == "gui") {
        const auto viewport = size() * devicePixelRatioF();
        const auto slot = guiClipRect(guiSlot(viewport), oversizedInGui, scene());
        const auto p = position * devicePixelRatioF();
        if (!slot.contains(QPoint(int(p.x()), viewport.height() - 1 - int(p.y()))))
            return -1;
    }
    bool ok = false;
    const auto inv = matrix().inverted(&ok);
    if (!ok)
        return -1;
    float x = float(position.x() / std::max(1, width()) * 2 - 1),
          y = float(1 - position.y() / std::max(1, height()) * 2);
    auto origin = inv.map(QVector3D(x, y, -1));
    auto ray = (inv.map(QVector3D(x, y, 1)) - origin).normalized();
    float closest = 1e30f;
    int selected = -1;
    for (int i = 0; i < scene().faces.size(); ++i)
        for (const auto &tri : {std::array<int, 3>{0, 1, 2}, std::array<int, 3>{0, 2, 3}}) {
            const auto &f = scene().faces[i];
            auto a = f.points[tri[0]], e1 = f.points[tri[1]] - a, e2 = f.points[tri[2]] - a;
            auto h = QVector3D::crossProduct(ray, e2);
            float det = QVector3D::dotProduct(e1, h);
            const bool twoSided = f.entityLayer == mc::EntityLayer::Overlay ||
                                  f.entityLayer == mc::EntityLayer::CutoutNoCull;
            if ((twoSided ? std::abs(det) : det) < 1e-7f)
                continue;
            auto s = origin - a;
            float u = QVector3D::dotProduct(s, h) / det;
            if (u < 0 || u > 1)
                continue;
            auto q = QVector3D::crossProduct(s, e1);
            float v = QVector3D::dotProduct(ray, q) / det;
            if (v < 0 || u + v > 1)
                continue;
            float t = QVector3D::dotProduct(e2, q) / det;
            if (t >= 0 && t < closest) {
                closest = t;
                selected = i;
            }
        }
    return selected;
}
void Cube::mousePressEvent(QMouseEvent *e) { last = pressed = e->position(); }
void Cube::mouseMoveEvent(QMouseEvent *e) {
    auto d = e->position() - last;
    const auto keys = e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier);
    if (displayManipulation && (e->buttons() & Qt::LeftButton) && keys) {
        // Shift: rotate display, Ctrl: translate, Ctrl+Shift: uniform scale.
        last = e->position();
        emit displayDragged(d, keys);
        return;
    }
    if (previewContext == "gui" || previewContext.startsWith("firstperson_")) {
        last = e->position();
        return;
    }
    if (e->buttons() & (Qt::MiddleButton | Qt::RightButton))
        cameraPan += QPointF(d.x(), -d.y()) * .008 / scale;
    else if (e->buttons() & Qt::LeftButton) {
        pitch += float(d.y()) * .57f;
        yaw += float(d.x()) * .57f;
    }
    last = e->position();
    if (e->buttons())
        update();
}
void Cube::mouseReleaseEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton && (e->position() - pressed).manhattanLength() < 4) {
        selectedFace = faceAt(e->position());
        update();
        emit faceSelected(selectedFace);
    }
}
void Cube::wheelEvent(QWheelEvent *e) {
    if (previewContext == "gui" || previewContext.startsWith("firstperson_"))
        return;
    scale = float(std::clamp(double(scale) * std::pow(1.002, e->angleDelta().y() / 3.), .05, 8.));
    update();
}
} // namespace nova
