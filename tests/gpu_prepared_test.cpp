// Runs against tests/gui_gpu_preview.py's analytical sprite/mask/text fixture.
// Also verifies sliced uploads, cancellation and unpublished partial frames.
#include "gpu_preview.h"
#include "layout_world.h"
#include <cstdio>
#include <future>
#include <stdexcept>

int main(int argc,char** argv) {
    int checks=0;
    auto check=[&](bool ok,const std::string& message) {
        ++checks;if(!ok)throw std::runtime_error(message);
    };
    ID3D11Device* device=nullptr;ID3D11DeviceContext* context=nullptr;
    try {
        const std::string path=argc>1?argv[1]:"tests/out/gui_gpu_preview/project/assets/Prefab/Gpu.prefab";
        std::string error;pr::PrefabTree tree;
        check(pr::loadPrefabTree(fs::u8path(path),tree,error),error);
        auto index=pr::AssetIndex::forPrefab(path);check(bool(index),"index");
        pr::TextRefresh refresh;pr::prepareTextLayout(tree.root,*index,refresh);
        pr::computeLayout(tree.root,1600,900,true,[&](pr::Node* n){pr::refreshAutoLabelSizes(n,*index,refresh);},true);
        // A 4 MiB external image forces multiple scanline uploads and exercises
        // the reference-image resource lifetime independently of sprite caches.
        pr::Node reference;reference.idx=-2;reference.width=160;reference.height=90;
        reference.worldAnchorX=800;reference.worldAnchorY=800;
        reference.externalImage=std::make_shared<pr::Image>(1024,1024,30,180,240,128);
        tree.root->children.push_back(&reference);
        pr::RenderOptions options;
        options.textRasterBackend=argc>2?argv[2]:"freetype";
        auto raster=pr::createTextRaster(options.textRasterBackend,error);check(bool(raster),error);
        options.textRaster=raster.get();
        // The CPU preparation runs without a D3D device or UI context.
        pr::RenderStats preparedStats;
        auto work=std::async(std::launch::async,[&] {
            pr::AtlasCache privateAtlas(*index);
            return GpuPreview::prepare(tree.root,*index,privateAtlas,options,preparedStats,error);
        });
        auto prepared=work.get();check(bool(prepared),error);
        check(GpuPreview::preparedBytes(*prepared)>4*1024*1024,"prepared bytes include decoded pixels");
        {
            // Recording checks the device-storage budget without allocating a
            // 256 MiB target. The fixture's deep chain exceeds the mask budget
            // at this canvas size, even though it fits the normal 1600x900 view.
            auto largeOptions=options;largeOptions.canvasWidth=largeOptions.canvasHeight=8192;
            GpuPreview::View fullView{0,0,8192,8192,1};
            pr::AtlasCache privateAtlas(*index);pr::RenderStats limitedStats;
            auto limited=GpuPreview::prepare(tree.root,*index,privateAtlas,largeOptions,limitedStats,error,size_t(-1),nullptr,&fullView);
            check(!limited && error.find("256 MiB")!=std::string::npos,"mask storage budget is enforced during recording");
            error.clear();
        }
        {
            pr::AtlasCache privateAtlas(*index);pr::RenderStats limitedStats;
            bool exceeded=false;
            auto limited=GpuPreview::prepare(tree.root,*index,privateAtlas,options,limitedStats,error,1024*1024,&exceeded);
            check(!limited && exceeded,"speculative preparation respects byte budget");
            error.clear();
        }
        D3D_FEATURE_LEVEL level{};
        check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,
            D3D11_SDK_VERSION,&device,&level,&context)),"create WARP device");
        {
            GpuPreview gpu(device,context);pr::AtlasCache atlas(*index);pr::RenderStats stats;
            check(gpu.render(tree.root,*index,atlas,options,stats,error),error);
            pr::Image baseline;check(gpu.readback(baseline,error),error);
            check(stats.drawnNodes==preparedStats.drawnNodes,"recorded draw stats");
            const size_t cacheBytes=gpu.cacheBytes();
            auto* oldView=gpu.view();
            // A fresh renderer exercises uploads rather than cache hits.
            GpuPreview cold(device,context);
            check(cold.beginPrepared(prepared,error),error);
            check(!cold.view(),"begin does not publish");
            int slices=0;
            while(true) {
                auto result=cold.stepPrepared(error,0);++slices;
                check(result!=GpuPreview::PrepareStep::Failed,error);
                if(result==GpuPreview::PrepareStep::Complete)break;
                check(!cold.view(),"partial image never published");
                check(slices<10000,"bounded completion");
            }
            check(slices>20,"zero budget slices upload and draws");
            pr::Image actual;check(cold.readback(actual,error),error);
            check(actual.pixels==baseline.pixels,"prepared frame pixel-identical to immediate frame");
            check(cold.cacheBytes()==cacheBytes,"prepared sprite/text cache retained");
            {
                GpuPreview interrupted(device,context);
                check(interrupted.beginPrepared(prepared,error),error);
                for(int step=0;step<12;++step)
                    check(interrupted.stepPrepared(error,0)==GpuPreview::PrepareStep::Pending,"interrupt during upload");
                interrupted.cancelPrepared();
                check(!interrupted.view() && !interrupted.preparedPending(),"cancel unpublished resources");
                check(interrupted.beginPrepared(prepared,error),error);
                while(interrupted.preparedPending())
                    check(interrupted.stepPrepared(error,4)!=GpuPreview::PrepareStep::Failed,error);
                check(interrupted.readback(actual,error),error);
                check(actual.pixels==baseline.pixels,"retry after cancelled upload pixel parity");
                check(interrupted.cacheBytes()==cacheBytes,"cancelled upload does not poison cache");
            }
            check(gpu.beginPrepared(prepared,error),error);
            check(gpu.stepPrepared(error,0)==GpuPreview::PrepareStep::Pending,"begin sliced frame");
            check(gpu.view()==oldView,"old frame remains visible");
            gpu.cancelPrepared();check(!gpu.preparedPending(),"cancel clears work");
            check(gpu.view()==oldView,"cancel preserves complete frame");
            check(gpu.readback(actual,error),error);check(actual.pixels==baseline.pixels,"cancel preserves pixels");
            check(cold.beginPrepared(prepared,error),error);
            check(cold.stepPrepared(error,0)==GpuPreview::PrepareStep::Pending,"cached reprepare yields");
            stats={};check(cold.render(tree.root,*index,atlas,options,stats,error),error);
            check(!cold.preparedPending(),"normal render supersedes pending frame");
            check(cold.cacheBytes()==cacheBytes,"normal render reuses prepared caches");
            check(cold.readback(actual,error),error);check(actual.pixels==baseline.pixels,"normal render after prepare parity");
            cold.invalidate();check(!cold.preparedPending() && cold.cacheBytes()==0,"invalidate releases pending/cache");
            {
                GpuPreview regionRenderer(device,context);
                GpuPreview::View region{80,70,530,740,1};
                stats={};check(regionRenderer.render(tree.root,*index,atlas,options,stats,error,&region),error);
                pr::Image cropped;check(regionRenderer.readback(cropped,error),error);
                check(cropped.width==530&&cropped.height==740,"region dimensions");
                for(int row=0;row<cropped.height;++row)
                    check(std::memcmp(cropped.at(0,row),baseline.at(80,70+row),size_t(cropped.width)*4)==0,
                          "region pixels match the original document grid");
                const std::string png="tests/out/gui_gpu_preview/streamed_fixture.png";
                check(regionRenderer.writePng(tree.root,*index,atlas,options,png,error),error);
                pr::Image encoded,straight;check(pr::decodePng(png,encoded,error),error);
                check(gpu.readback(straight,error,true),error);
                check(pr::writePngRgba("tests/out/gui_gpu_preview/streamed_fixture_expected.png",straight,error),error);
                check(encoded.width==straight.width&&encoded.height==straight.height&&encoded.pixels==straight.pixels,
                      "streamed PNG preserves RGBA and original document dimensions");
            }
            {
                auto small=options;small.canvasWidth=small.canvasHeight=16;small.showBackground=true;
                pr::Node mask;mask.width=mask.height=8;
                ordered_json maskData={{"_enabled",true},{"_type",0}};
                pr::Comp maskComponent;maskComponent.type="cc.Mask";maskComponent.data=&maskData;
                maskComponent.owner=&mask;mask.comps.push_back(maskComponent);
                pr::Node content;content.parent=&mask;content.width=content.height=16;
                content.externalImage=std::make_shared<pr::Image>(1,1,220,40,10,255);
                mask.children.push_back(&content);
                GpuPreview display(device,context);
                for(double scale:{1.,.5}) for(int center:{-4,20}) {
                    mask.worldAnchorX=content.worldAnchorX=center;
                    mask.worldAnchorY=content.worldAnchorY=16-center;
                    GpuPreview::View view{-12,-12,40,40,scale,true};
                    check(display.render(&mask,*index,atlas,small,stats,error,&view),error);
                    pr::Image pixels;check(display.readback(pixels,error),error);
                    auto pixel=[&](int x,int y){return pixels.at(int((x+12)*scale),int((y+12)*scale));};
                    check(pixel(center,center)[0]==220 && pixel(center,center)[3]==255,"content outside the logical canvas");
                    check(pixel(center+5,center)[3]==0,"component mask still clips the oversized child");
                    check(pixel(8,8)[0]==30 && pixel(8,8)[3]==255 && pixel(-10,8)[3]==0,"background covers only the canvas");
                    auto packet=GpuPreview::prepare(&mask,*index,atlas,small,stats,error,size_t(-1),nullptr,&view);
                    check(bool(packet),error);check(display.beginPrepared(packet,error),error);
                    while(display.preparedPending())check(display.stepPrepared(error,4)!=GpuPreview::PrepareStep::Failed,error);
                    pr::Image replay;check(display.readback(replay,error),error);
                    check(replay.pixels==pixels.pixels,"prepared off-canvas display matches immediate render");
                }
            }
            {
                pr::Node background; background.idx=-100;background.width=20000;background.height=128;
                background.worldAnchorX=10000;background.worldAnchorY=64;
                background.externalImage=std::make_shared<pr::Image>(2,2,40,80,120,255);
                pr::Node foreground;foreground.idx=-101;foreground.width=100;foreground.height=64;
                foreground.worldAnchorX=19900;foreground.worldAnchorY=64;foreground.opacity=128;foreground.parent=&background;
                foreground.externalImage=std::make_shared<pr::Image>(1,1,200,30,20,255);
                background.children.push_back(&foreground);
                auto large=options;large.canvasWidth=20000;large.canvasHeight=128;
                GpuPreview largeRenderer(device,context);
                stats={};check(largeRenderer.render(&background,*index,atlas,large,stats,error),error);
                pr::Image overview;check(largeRenderer.readback(overview,error),error);
                check(overview.width<=2048&&overview.height<=2048&&largeRenderer.viewRect().width==20000,
                      "large canvas uses a bounded overview without losing logical dimensions");
                GpuPreview::View view{19800,0,200,128,1};
                stats={};check(largeRenderer.render(&background,*index,atlas,large,stats,error,&view),error);
                pr::Image detail;check(largeRenderer.readback(detail,error),error);
                check(detail.width==200&&detail.height==128,"large canvas detail dimensions");
                check(detail.at(10,64)[0]==40&&detail.at(10,64)[1]==80,"large view background alignment");
                check(std::abs(int(detail.at(100,64)[0])-120)<=1&&std::abs(int(detail.at(100,64)[1])-55)<=1,
                      "large view transformed child and alpha");
                pr::Image full;check(largeRenderer.renderImage(&background,*index,atlas,large,full,error),error);
                check(full.width==20000&&full.height==128,"large document readback retains original size");
                for(int row=0;row<detail.height;++row)
                    check(std::memcmp(detail.at(0,row),full.at(19800,row),size_t(detail.width)*4)==0,"large tiles stitch exactly");
                check(largeRenderer.viewRect()==view,"document readback preserves the visible view");
                const std::string largePng="tests/out/gui_gpu_preview/large_stream.png";
                check(largeRenderer.writePng(&background,*index,atlas,large,largePng,error),error);
                pr::Image encoded;check(pr::decodePng(largePng,encoded,error),error);
                check(encoded.width==full.width&&encoded.height==full.height&&encoded.pixels==full.pixels,
                      "large PNG is full resolution and matches tiled pixels");
                std::string previousBytes,afterCancel;
                check(readFileBin(fs::u8path(largePng),previousBytes,error),error);
                check(!largeRenderer.writePng(&background,*index,atlas,large,largePng,error,
                    [](int rows,int){return rows==0;}),"stream export can be cancelled before publication");
                error.clear();check(readFileBin(fs::u8path(largePng),afterCancel,error),error);
                check(previousBytes==afterCancel,"cancelled export preserves the existing file");
                check(largeRenderer.viewRect()==view,"stream export preserves the visible view");
                GpuPreview::View invalid{20000,0,100,100,1};
                check(!largeRenderer.render(&background,*index,atlas,large,stats,error,&invalid),"invalid region rejected");
                check(largeRenderer.viewRect()==view,"failed view retains published region");error.clear();
                pr::Image retained;check(largeRenderer.readback(retained,error),error);
                check(retained.pixels==detail.pixels,"failed view preserves completed pixels");
                // Fail after drawing the background, rather than rejecting the
                // view before touching the staging target.
                pr::Node broken=foreground;broken.externalImage.reset();broken.comps.clear();
                ordered_json invalidSprite={{"_enabled",true},{"_type",99},{"_spriteFrame",{{"__uuid__","invalid-type"}}}};
                pr::Comp brokenComponent;brokenComponent.type="cc.Sprite";brokenComponent.data=&invalidSprite;
                brokenComponent.owner=&broken;broken.comps.push_back(brokenComponent);
                background.children.push_back(&broken);
                GpuPreview::View nextView{19790,0,210,128,1};
                check(!largeRenderer.render(&background,*index,atlas,large,stats,error,&nextView)&&
                      error.find("Sprite")!=std::string::npos,"mid-frame sprite failure is reported");
                background.children.pop_back();error.clear();
                check(largeRenderer.viewRect()==view,"mid-frame failure retains published region");
                check(largeRenderer.readback(retained,error),error);
                check(retained.pixels==detail.pixels,"mid-frame failure preserves completed pixels");
                check(largeRenderer.render(&background,*index,atlas,large,stats,error,&view),error);
                check(largeRenderer.readback(retained,error),error);
                check(retained.pixels==detail.pixels,"retry after mid-frame failure recovers staging target");
                pr::AtlasCache backgroundAtlas(*index);pr::RenderStats recordedStats;
                auto recorded=GpuPreview::prepare(&background,*index,backgroundAtlas,large,recordedStats,error);
                check(bool(recorded),error);check(largeRenderer.beginPrepared(recorded,error),error);
                while(largeRenderer.preparedPending())
                    check(largeRenderer.stepPrepared(error,4)!=GpuPreview::PrepareStep::Failed,error);
                check(largeRenderer.readback(retained,error),error);
                check(retained.pixels==overview.pixels,"large prepared overview matches immediate output");
                pr::Node tall=background;tall.children.clear();tall.width=8000;tall.height=9000;
                tall.worldAnchorX=4000;tall.worldAnchorY=4500;
                auto tallOptions=large;tallOptions.canvasWidth=8000;tallOptions.canvasHeight=9000;
                check(!largeRenderer.renderImage(&tall,*index,atlas,tallOptions,retained,error),
                      "full CPU readback is bounded above 256 MiB");error.clear();
                const std::string tallPng="tests/out/gui_gpu_preview/large_stream_288mb.png";
                check(largeRenderer.writePng(&tall,*index,atlas,tallOptions,tallPng,error),error);
                std::string header;check(readFileBin(fs::u8path(tallPng),header,error),error);
                auto bigEndian=[&](size_t offset) {uint32_t value=0;for(int i=0;i<4;++i)value=(value<<8)|uint8_t(header[offset+i]);return value;};
                check(header.size()>24&&bigEndian(16)==8000&&bigEndian(20)==9000,
                      "streaming export exceeds the full-image memory limit without downscaling");
            }
            {
                pr::Node* source=nullptr;
                for(auto& entry:tree.storage)if(entry->name=="rectangularRotatedSource")source=entry.get();
                check(source,"rectangular rotated fixture exists");
                pr::Node sprite=*source;sprite.active=true;sprite.parent=nullptr;sprite.children.clear();
                sprite.worldAnchorX=3;sprite.worldAnchorY=5;sprite.hasLinear=false;
                sprite.worldScaleX=sprite.worldScaleY=1;sprite.worldRotationZ=0;
                auto data=sprite.sprite()->json();
                for(auto& component:sprite.comps){component.owner=&sprite;if(component.type=="cc.Sprite")component.data=&data;}
                auto small=options;small.canvasWidth=6;small.canvasHeight=10;
                GpuPreview rotated(device,context);
                ordered_json extData={{"_enabled",true},{"flippedX",false},{"flippedY",false}};
                pr::Comp ext;ext.type="cc.SpriteExt";ext.data=&extData;ext.owner=&sprite;sprite.comps.push_back(ext);
                auto checkReflections=[&] {
                    const pr::Image original=actual;
                    for(const auto axes:std::array<std::array<bool,2>,3>{{{{true,false}},{{false,true}},{{true,true}}}}) {
                        extData["flippedX"]=axes[0];extData["flippedY"]=axes[1];
                        check(rotated.render(&sprite,*index,atlas,small,stats,error),error);
                        check(rotated.readback(actual,error),error);
                        for(int y=0;y<actual.height;++y)for(int x=0;x<actual.width;++x)
                            check(std::memcmp(actual.at(x,y),original.at(axes[0]?actual.width-1-x:x,axes[1]?actual.height-1-y:y),4)==0,
                                  "SpriteExt mirrors the full sprite including asymmetric borders and offsets");
                    }
                    extData["_enabled"]=false;
                    check(rotated.render(&sprite,*index,atlas,small,stats,error),error);
                    check(rotated.readback(actual,error),error);
                    check(actual.pixels==original.pixels,"disabled SpriteExt does not reflect the image");
                    extData["_enabled"]=true;extData["flippedX"]=false;extData["flippedY"]=false;
                };
                for(int kind:{0,1}) {
                    data["_type"]=kind;
                    check(rotated.render(&sprite,*index,atlas,small,stats,error),error);
                    check(rotated.readback(actual,error),error);
                    for(int y=0;y<10;++y)for(int x=0;x<6;++x) {
                        const auto* pixel=actual.at(x,y);
                        check(pixel[0]==(9-y)*20&&pixel[1]==x*30&&pixel[2]==255&&pixel[3]==255,
                              "rectangular rotated simple/sliced source pixels");
                    }
                    checkReflections();
                }
                data["_type"]=0;data["_isTrimmedMode"]=false;
                sprite.width=10;sprite.height=14;sprite.worldAnchorX=5;sprite.worldAnchorY=7;
                small.canvasWidth=10;small.canvasHeight=14;
                check(rotated.render(&sprite,*index,atlas,small,stats,error),error);
                check(rotated.readback(actual,error),error);
                for(int y=0;y<14;++y)for(int x=0;x<10;++x) {
                    const bool inside=x>=3&&x<9&&y>=3&&y<13;const auto* pixel=actual.at(x,y);
                    check(pixel[3]==(inside?255:0),"untrimmed atlas uses frame offset and original dimensions");
                    if(inside)check(pixel[0]==(12-y)*20&&pixel[1]==(x-3)*30,"untrimmed rotated atlas preserves texels");
                }
                checkReflections();
                data["_type"]=3;data["_fillType"]=2;data["_fillStart"]=.07;data["_fillRange"]=.21;
                data["_fillCenter"]={{"x",.37},{"y",.43}};
                check(rotated.render(&sprite,*index,atlas,small,stats,error),error);
                check(rotated.readback(actual,error),error);checkReflections();
                data["_type"]=0;
                pr::Node parent;parent.idx=-150;parent.opacity=200;parent.children.push_back(&sprite);
                sprite.parent=&parent;sprite.opacity=200;
                check(rotated.render(&parent,*index,atlas,small,stats,error),error);
                check(rotated.readback(actual,error),error);
                check(actual.at(5,5)[3]==156,"cascaded sprite opacity truncates to the engine vertex alpha byte");
                parent.opacity=85;sprite.opacity=3;
                check(rotated.render(&parent,*index,atlas,small,stats,error),error);
                check(rotated.readback(actual,error),error);
                check(actual.at(5,5)[3]==1,"opacity cascade retains the engine multiplication order");
            }
            {
                auto pixels=std::make_shared<pr::Image>(20000,8);
                for(int y=0;y<pixels->height;++y)for(int x=0;x<pixels->width;++x) {
                    auto* p=pixels->at(x,y);p[0]=uint8_t((x/2048)*20);p[1]=uint8_t(y*20);p[2]=(x&1)?255:0;p[3]=255;
                }
                pr::Node wide;wide.idx=-120;wide.width=20000;wide.height=8;wide.worldAnchorX=10000;wide.worldAnchorY=4;
                wide.externalImage=pixels;
                auto wideOptions=options;wideOptions.canvasWidth=20000;wideOptions.canvasHeight=8;
                GpuPreview wideRenderer(device,context);pr::Image actual;
                check(wideRenderer.renderImage(&wide,*index,atlas,wideOptions,actual,error),error);
                check(actual.width==pixels->width&&actual.height==pixels->height,"oversized source dimensions retained");
                if(actual.pixels!=pixels->pixels) {
                    pr::writePngRgba("tests/out/gui_gpu_preview/wide_source_actual.png",actual,error);
                    pr::writePngRgba("tests/out/gui_gpu_preview/wide_source_expected.png",*pixels,error);
                }
                check(actual.pixels==pixels->pixels,"oversized source tiles preserve native pixels and seams");
                GpuPreview::View view{16000,0,512,8,1};pr::RenderStats wideStats;
                check(wideRenderer.render(&wide,*index,atlas,wideOptions,wideStats,error,&view),error);
                pr::Image immediate;check(wideRenderer.readback(immediate,error),error);
                pr::AtlasCache privateAtlas(*index);pr::RenderStats recordedStats;
                auto preparedWide=GpuPreview::prepare(&wide,*index,privateAtlas,wideOptions,recordedStats,error,size_t(-1),nullptr,&view);
                check(bool(preparedWide),error);check(wideRenderer.beginPrepared(preparedWide,error),error);
                while(wideRenderer.preparedPending())check(wideRenderer.stepPrepared(error,4)!=GpuPreview::PrepareStep::Failed,error);
                check(wideRenderer.readback(actual,error),error);
                check(actual.pixels==immediate.pixels,"oversized source prepared/direct parity");
                pr::Node* spriteSource=nullptr;pr::Node* maskSource=nullptr;pr::Node* periodicSource=nullptr;
                for(auto& entry:tree.storage) {
                    if(entry->name=="wideSpriteSource")spriteSource=entry.get();
                    if(entry->name=="wideMaskSource")maskSource=entry.get();
                    if(entry->name=="periodicSpriteSource")periodicSource=entry.get();
                }
                check(spriteSource&&maskSource,"large sprite fixtures exist");
                pr::Node sprite=*spriteSource;sprite.active=true;sprite.parent=nullptr;sprite.children.clear();
                sprite.worldAnchorX=10000;sprite.worldAnchorY=4;sprite.hasLinear=false;sprite.worldRotationZ=0;
                sprite.worldScaleX=sprite.worldScaleY=1;
                auto spriteData=sprite.sprite()->json();
                for(auto& component:sprite.comps){component.owner=&sprite;if(component.type=="cc.Sprite")component.data=&spriteData;}
                for(int kind:{0,1,2}) {
                    spriteData["_type"]=kind;
                    check(wideRenderer.renderImage(&sprite,*index,atlas,wideOptions,actual,error),error);
                    check(actual.pixels==pixels->pixels,"large simple/sliced/tiled sprite source parity");
                }
                spriteData["_type"]=3;spriteData["_fillType"]=0;spriteData["_fillStart"]=0;spriteData["_fillRange"]=.5;
                check(wideRenderer.renderImage(&sprite,*index,atlas,wideOptions,actual,error),error);
                for(int x:{0,2047,2048,8191,9999})check(actual.at(x,4)[3]==255,"large filled sprite inside");
                for(int x:{10000,16384,19999})check(actual.at(x,4)[3]==0,"large filled sprite outside");
                auto fillOptions=options;fillOptions.canvasWidth=200;fillOptions.canvasHeight=100;
                sprite.width=120;sprite.height=40;sprite.worldAnchorX=100;sprite.worldAnchorY=50;
                spriteData["_fillType"]=2;spriteData["_fillStart"]=0;spriteData["_fillRange"]=.125;
                spriteData["_fillCenter"]={{"x",.5},{"y",.5}};
                check(wideRenderer.renderImage(&sprite,*index,atlas,fillOptions,actual,error),error);
                check(actual.at(120,35)[3]==255&&actual.at(105,32)[3]==0,
                      "radial fill angles use physical width and height");
                const auto positive=actual.pixels;
                spriteData["_fillStart"]=.125;spriteData["_fillRange"]=-.125;
                check(wideRenderer.renderImage(&sprite,*index,atlas,fillOptions,actual,error),error);
                check(actual.pixels==positive,"negative radial fill has the same geometric sweep");
                spriteData["_fillType"]=0;spriteData["_fillStart"]=0;spriteData["_fillRange"]=.5;
                sprite.width=101;sprite.worldAnchorX=100.5;
                check(wideRenderer.renderImage(&sprite,*index,atlas,fillOptions,actual,error),error);
                check(actual.at(99,50)[3]==255&&actual.at(100,50)[3]==0,"bar fill excludes its right boundary");
                pr::Node mask;mask.idx=-140;mask.width=20000;mask.height=8;mask.worldAnchorX=10000;mask.worldAnchorY=4;
                ordered_json maskData={{"_enabled",true},{"_type",2},{"_spriteFrame",maskSource->sprite()->json().at("_spriteFrame")},{"_N$alphaThreshold",.5},{"_N$inverted",false}};
                pr::Comp maskComponent;maskComponent.type="cc.Mask";maskComponent.data=&maskData;maskComponent.owner=&mask;mask.comps.push_back(maskComponent);
                pr::Node content=wide;content.parent=&mask;content.externalImage=std::make_shared<pr::Image>(1,1,255,255,255,255);
                mask.children.push_back(&content);
                for(bool inverted:{false,true}) {
                    maskData["_N$inverted"]=inverted;
                    check(wideRenderer.renderImage(&mask,*index,atlas,wideOptions,actual,error),error);
                    for(int x:{0,2048,9999,10000,16384,19999})
                        check(actual.at(x,4)[3]==(((x<10000)!=inverted)?255:0),"large image mask and inversion across tiles");
                }
                check(periodicSource,"periodic sprite fixture exists");
                pr::Node periodic=*periodicSource;periodic.active=true;periodic.parent=nullptr;
                periodic.worldAnchorX=10000;periodic.worldAnchorY=4;periodic.hasLinear=false;
                check(wideRenderer.renderImage(&periodic,*index,atlas,wideOptions,actual,error),error);
                for(int x=0;x<actual.width;++x) {
                    const auto* pixel=actual.at(x,4);
                    check(pixel[x%3]==255&&pixel[(x+1)%3]==0&&pixel[(x+2)%3]==0&&pixel[3]==255,
                          "long non-power-of-two tile period stays pixel exact");
                }
            }
            std::printf("[PASS] prepared GPU parity/lifecycle: %d checks, %d slices, %zu bytes\n",checks,slices,GpuPreview::preparedBytes(*prepared));
        }
        context->Release();device->Release();return 0;
    } catch(const std::exception& e) {
        std::fprintf(stderr,"[FAIL] %s (%d checks)\n",e.what(),checks);
        if(context)context->Release();if(device)device->Release();return 1;
    }
}
