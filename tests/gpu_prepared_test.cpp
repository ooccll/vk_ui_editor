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
        options.textRasterBackend="freetype";
        auto raster=pr::createTextRaster("freetype",error);check(bool(raster),error);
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
            pr::AtlasCache privateAtlas(*index);pr::RenderStats limitedStats;
            auto limited=GpuPreview::prepare(tree.root,*index,privateAtlas,largeOptions,limitedStats,error);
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
            std::printf("[PASS] prepared GPU parity/lifecycle: %d checks, %d slices, %zu bytes\n",checks,slices,GpuPreview::preparedBytes(*prepared));
        }
        context->Release();device->Release();return 0;
    } catch(const std::exception& e) {
        std::fprintf(stderr,"[FAIL] %s (%d checks)\n",e.what(),checks);
        if(context)context->Release();if(device)device->Release();return 1;
    }
}
