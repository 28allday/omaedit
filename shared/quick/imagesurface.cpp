#include "imagesurface.h"
#include <QQuickWindow>
#include <QSGImageNode>
#include <QSGRectangleNode>
#include <QSGTexture>
#include <QSGTransformNode>
#include <QCoreApplication>
#include <QPointer>
#include <QRunnable>
#include <rhi/qrhi.h>
#include <functional>
#include <memory>
namespace SuiteQuick {
namespace {
struct UploadImage {
    QImage image;
    QRhiTexture::Format format = QRhiTexture::RGBA8;
    bool hasAlpha = false;
};
UploadImage prepareUpload(const QImage &source, QRhi *rhi) {
    UploadImage out;
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
    if (rhi->isTextureFormatSupported(QRhiTexture::BGRA8)) {
        if (source.format() == QImage::Format_ARGB32_Premultiplied) {
            out.image = source;
            out.format = QRhiTexture::BGRA8;
            out.hasAlpha = true;
            return out;
        }
        if (source.format() == QImage::Format_RGB32) {
            out.image = source;
            out.format = QRhiTexture::BGRA8;
            out.hasAlpha = false;
            return out;
        }
    }
#endif
    if (source.format() == QImage::Format_RGBA8888_Premultiplied) {
        out.image = source;
        out.format = QRhiTexture::RGBA8;
        out.hasAlpha = true;
        return out;
    }
    if (source.format() == QImage::Format_RGBX8888) {
        out.image = source;
        out.format = QRhiTexture::RGBA8;
        out.hasAlpha = false;
        return out;
    }
    out.hasAlpha = source.hasAlphaChannel();
    out.format = QRhiTexture::RGBA8;
    out.image = source.convertToFormat(out.hasAlpha ? QImage::Format_RGBA8888_Premultiplied
                                                    : QImage::Format_RGBX8888);
    return out;
}
// Persistent RHI texture updated in place so video playback avoids recreating
// image allocations and scene-graph nodes on every frame.
class SurfaceTexture final : public QSGTexture {
public:
    SurfaceTexture(QRhi *rhi, std::unique_ptr<QRhiTexture> texture, QSize size,
                   QRhiTexture::Format format, bool hasAlpha)
        : m_rhi(rhi), m_texture(std::move(texture)), m_size(size),
          m_format(format), m_hasAlpha(hasAlpha) {}
    qint64 comparisonKey() const override {
        return m_texture ? qint64(qintptr(m_texture.get())) : qint64(qintptr(this));
    }
    QRhiTexture *rhiTexture() const override { return m_texture.get(); }
    QSize textureSize() const override { return m_size; }
    bool hasAlphaChannel() const override { return m_hasAlpha; }
    bool hasMipmaps() const override { return false; }
    bool matches(QRhi *rhi, QSize size, QRhiTexture::Format format, bool hasAlpha) const {
        return m_rhi == rhi && m_texture && m_size == size && m_format == format && m_hasAlpha == hasAlpha;
    }
    void stage(const QImage &image) {
        m_pending = image;
        m_dirty = true;
    }
    void commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *resourceUpdates) override {
        if (!m_dirty || !m_texture || !resourceUpdates || m_rhi != rhi || m_pending.isNull())
            return;
        QRhiTextureSubresourceUploadDescription subres(m_pending);
        resourceUpdates->uploadTexture(m_texture.get(), QRhiTextureUploadEntry(0, 0, subres));
        m_pending = QImage();
        m_dirty = false;
    }
private:
    QRhi *m_rhi = nullptr;
    std::unique_ptr<QRhiTexture> m_texture;
    QSize m_size;
    QRhiTexture::Format m_format = QRhiTexture::RGBA8;
    bool m_hasAlpha = false;
    QImage m_pending;
    bool m_dirty = false;
};
// An identity transform retains inherited clip/opacity/matrix state when late
// worker results insert image children into an already-rendered software scene.
class SurfaceNode : public QSGTransformNode {
public:
    QSGRectangleNode *surround=nullptr,*frame=nullptr;
    QSGImageNode *images[3]{};
    SurfaceTexture *rhiTextures[3]{};
    qint64 keys[3]{};
    quint64 presentation=0;
    explicit SurfaceNode(QQuickWindow *window) {
        surround=window->createRectangleNode();
        if(surround){surround->setColor(Qt::black);appendChildNode(surround);}
        frame=window->createRectangleNode();
        if(frame){frame->setColor(Qt::transparent);appendChildNode(frame);}
    }
    bool set(int index,const QImage &image,const QRectF &rect,QQuickWindow *window) {
        auto *node=images[index];
        if(image.isNull()) {
            if(node){removeChildNode(node);delete node;images[index]=nullptr;}
            rhiTextures[index]=nullptr;
            keys[index]=0;return true;
        }
        if(!node || keys[index]!=image.cacheKey()) {
            QRhi *rhi=window->rhi();
            QSGTexture *texture=nullptr;
            SurfaceTexture *persistent=nullptr;
            if(rhi) {
                const UploadImage prepared=prepareUpload(image,rhi);
                const QSize size=prepared.image.size();
                if(node && rhiTextures[index] &&
                   rhiTextures[index]->matches(rhi,size,prepared.format,prepared.hasAlpha)) {
                    rhiTextures[index]->stage(prepared.image);
                    node->markDirty(QSGNode::DirtyMaterial);
                    keys[index]=image.cacheKey();
                    node->setSourceRect(QRectF(QPointF(),image.size()));
                    node->setRect(rect);
                    return true;
                }
                const int maxDim=rhi->resourceLimit(QRhi::TextureSizeMax);
                if(size.width()>0 && size.height()>0 && (maxDim<=0 || (size.width()<=maxDim && size.height()<=maxDim))) {
                    std::unique_ptr<QRhiTexture> gpuTex(
                        rhi->newTexture(prepared.format,size,1,QRhiTexture::Flags()));
                    if(gpuTex && gpuTex->create()) {
                        persistent=new SurfaceTexture(rhi,std::move(gpuTex),size,prepared.format,prepared.hasAlpha);
                        persistent->setFiltering(QSGTexture::Linear);
                        persistent->stage(prepared.image);
                        texture=persistent;
                    }
                }
            }
            if(!texture)texture=window->createTextureFromImage(image);
            if(!texture){if(node)node->setRect({});return false;}
            // Replace the owning node as a unit: backend implementations differ
            // in how setTexture handles a previously owned texture.
            if(node){removeChildNode(node);delete node;}
            rhiTextures[index]=nullptr;
            node=window->createImageNode();images[index]=node;
            if(!node){delete texture;return false;}
            node->setTexture(texture);node->setOwnsTexture(true);node->setFiltering(QSGTexture::Linear);
            rhiTextures[index]=persistent;
            QSGNode *previous=frame?static_cast<QSGNode*>(frame):surround;for(int i=0;i<index;++i)if(images[i])previous=images[i];
            if(previous)insertChildNodeAfter(node,previous);else prependChildNode(node);
            keys[index]=image.cacheKey();
        }
        node->setSourceRect(QRectF(QPointF(),image.size()));node->setRect(rect);return true;
    }
};
class Rendered : public QRunnable {
    QPointer<ImageSurface> m_item;quint64 m_serial;
public:
    Rendered(ImageSurface *item,quint64 serial):m_item(item),m_serial(serial){}
    void run() override {
        const auto item=m_item;const auto serial=m_serial;
        // Dereference the guarded GUI object only on its own thread.
        QMetaObject::invokeMethod(QCoreApplication::instance(),[item,serial]{if(item)emit item->imageRendered(serial);},Qt::QueuedConnection);
    }
};
}
ImageSurface::ImageSurface(QQuickItem *parent):QQuickItem(parent){setFlag(ItemHasContents);setClip(true);}
void ImageSurface::setImage(const QImage &image,quint64 presentation){if(m_image.cacheKey()==image.cacheKey() && m_presentation==presentation)return;m_image=image;m_presentation=presentation;update();}
void ImageSurface::setImageRect(const QRectF &rect){if(m_rect==rect)return;m_rect=rect;update();}
void ImageSurface::setBackdrop(const QColor &surround,const QColor &frame){if(m_surround==surround && m_frame==frame)return;m_surround=surround;m_frame=frame;update();}
void ImageSurface::setLayers(const QImage &background,const QImage &foreground){m_background=background;m_foreground=foreground;update();}
QSGNode *ImageSurface::updatePaintNode(QSGNode *old,UpdatePaintNodeData *) {
    if(!window()){delete old;return nullptr;}
    auto *node=static_cast<SurfaceNode*>(old);if(!node)node=new SurfaceNode(window());
    if(node->surround){node->surround->setRect(boundingRect());if(node->surround->color()!=m_surround)node->surround->setColor(m_surround);}
    if(node->frame){
        const QRectF frame=m_image.isNull() || m_frame.alpha()==0 ? QRectF() : m_rect;
        node->frame->setRect(frame);if(node->frame->color()!=m_frame)node->frame->setColor(m_frame);
    }
    node->set(0,m_background,boundingRect(),window());
    const bool changed=node->keys[1]!=m_image.cacheKey();
    const bool ready=node->set(1,m_image,m_rect,window());
    if(ready && changed && !m_image.isNull())++m_uploads;
    node->set(2,m_foreground,boundingRect(),window());
    if(ready && !m_image.isNull() && m_presentation && node->presentation!=m_presentation) {
        node->presentation=m_presentation;
        window()->scheduleRenderJob(new Rendered(this,m_presentation),QQuickWindow::AfterRenderingStage);
    }
    return node;
}
}
