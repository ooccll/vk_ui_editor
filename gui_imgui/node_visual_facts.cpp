#include "editor_context.h"
#include "node_visual_facts.h"
#include "measurement_geometry.h"
#include "editor_selection.h"
#include "editor_reference.h"
#include "bmfont.h"
#include "font_resolve.h"
#include "text_label.h"
#include "text_rich.h"
#include "vertical_label_layout.h"

namespace editor {
namespace {
ordered_json unavailable(const std::string& reason) {
    return {{"available",false},{"reason",reason},{"bounds",nullptr}};
}
void prepareCache(WorkspaceState& st) {
    if(st.preview.factsFrame!=st.preview.frameSerial) {
        st.preview.factsFrame=st.preview.frameSerial;
        st.preview.boundFacts.clear();st.preview.textFacts.clear();
        st.preview.pixelMasks.clear();
    }
}
pr::Node* previewNode(WorkspaceState& st,int id) {
    if(!st.preview.previewTree)return nullptr;
    auto it=st.preview.previewTree->byIdx.find(id);
    return it==st.preview.previewTree->byIdx.end()?nullptr:it->second;
}
ordered_json identity(WorkspaceState& st,int id) {
    return {{"id",id},{"token",nodeSelectionToken(st,id)}};
}
ordered_json metadata(WorkspaceState& st,int id) {
    return {{"object",identity(st,id)},{"revision",st.editDocument->revision},
        {"renderedRevision",st.preview.renderedRevision},{"frameSerial",st.preview.frameSerial},
        {"coordinateSpace","document"},{"unit","px"},{"xDirection","right"},{"yDirection","down"},
        {"alphaThreshold",32},{"includesChildren",false},{"includesOcclusion",false}};
}
ordered_json imageBounds(const pr::Image& image,double dx,double dy,const std::string& emptyReason) {
    int l=0,t=0,r=0,b=0;
    if(!pr::alphaBounds(image,32,l,t,r,b))return unavailable(emptyReason);
    uint64_t count=0;for(size_t i=3;i<image.pixels.size();i+=4)if(image.pixels[i]>=32)++count;
    return {{"available",true},{"bounds",prefab_ai::rectangle(l-dx,t-dy,r+1-dx,b+1-dy)},{"pixelCount",count}};
}
ordered_json layerFacts(WorkspaceState& st,int id,const std::string& kind,bool keepPixels=false,const std::string& requestedClip="unclipped") {
    prepareCache(st);
    auto& cache=st.preview.boundFacts[id];
    if(cache.contains(kind)&&(!keepPixels||kind=="control"||!cache[kind].value(requestedClip,ordered_json::object()).value("available",false)
        ||st.preview.pixelMasks.get({id,kind,requestedClip})))return cache[kind];
    auto* n=previewNode(st,id);
    auto result=ordered_json::object();
    auto missing=[&](const std::string& reason){return ordered_json{{"unclipped",unavailable(reason)},{"clipped",unavailable(reason)},{"clipping",{{"known",false},{"changed",nullptr}}}};};
    if(!n)return cache[kind]=missing("node_not_in_preview");
    if(kind=="control") {
        const double l=n->absLeft,t=st.canvas.previewCanvasHeight-n->absBottom-n->absHeight;
        if(!std::isfinite(l)||!std::isfinite(t)||!std::isfinite(n->absWidth)||!std::isfinite(n->absHeight)||n->absWidth<=0||n->absHeight<=0)
            return cache[kind]={{"unclipped",unavailable("invalid_geometry")}};
        return cache[kind]={{"unclipped",{{"available",true},{"bounds",prefab_ai::rectangle(l,t,l+n->absWidth,t+n->absHeight)}}}};
    }
    if(kind=="visual") {
        auto image=layerFacts(st,id,"image",keepPixels,requestedClip);
        auto imageMask=keepPixels?st.preview.pixelMasks.get({id,"image",requestedClip}):nullptr;
        auto text=layerFacts(st,id,"textVisual",keepPixels,requestedClip);
        if(keepPixels)st.preview.pixelMasks.put({id,"visual",requestedClip},prefab_ai::spatial::unionMask(imageMask,st.preview.pixelMasks.get({id,"textVisual",requestedClip})));
        for(const char* clip:{"unclipped","clipped"}) {
            const auto& a=image[clip];const auto& b=text[clip];
            auto benign=[](const ordered_json& x) {const auto r=x.value("reason","");return r=="no_component"||r=="empty_content"||r=="transparent_or_below_threshold"||r=="hidden"||r=="fully_clipped"||r=="layer_disabled";};
            if((!a.value("available",false)&&!benign(a))||(!b.value("available",false)&&!benign(b)))result[clip]=unavailable("incomplete_visual_layer");
            else if(!a.value("available",false))result[clip]=!b.value("available",false)&&b.value("reason","")=="no_component"?a:b;
            else if(!b.value("available",false))result[clip]=a;
            else {const auto& x=a["bounds"];const auto& y=b["bounds"];
                result[clip]={{"available",true},{"bounds",prefab_ai::rectangle(std::min(double(x["left"]),double(y["left"])),
                    std::min(double(x["top"]),double(y["top"])),std::max(double(x["right"]),double(y["right"])),std::max(double(x["bottom"]),double(y["bottom"])))}};}
            result[clip].erase("pixelCount");
        }
        const auto known=[](const ordered_json& x){return x["clipping"].value("known",false)||x["unclipped"].value("reason","")=="no_component";};
        const bool k=known(image)&&known(text);
        result["clipping"]={{"known",k},{"changed",k?ordered_json(image["clipping"].value("changed",ordered_json(false))==true||text["clipping"].value("changed",ordered_json(false))==true):ordered_json(nullptr)}};
        return cache[kind]=result;
    }
    const bool image=kind=="image";
    if(image&&!n->sprite()&&!n->externalImage)return cache[kind]=missing("no_component");
    if(!image&&!n->label()&&!n->richText())return cache[kind]=missing("no_component");
    if(!st.preview.visualProbeIndex||!st.preview.visualProbeAtlas)return cache[kind]=missing("probe_unavailable");
    pr::RenderOptions options;options.canvasWidth=st.canvas.previewCanvasWidth;options.canvasHeight=st.canvas.previewCanvasHeight;
    options.textRasterBackend=st.preview.previewRenderOptions.textRasterBackend;
    options.textRaster=st.preview.previewTextRaster.get();
    options.sprites=st.preview.sprites;options.showText=!st.preview.noText;
    options.probeGpuText=st.preview.gpuFrame;
    options.hiddenNodes=st.selection.hiddenNodes;options.forcedVisibleNodes=st.selection.forcedVisibleNodes;
    options.probeSelfImageOnly=image;options.probeSelfTextOnly=!image;options.probeGlyphOnly=kind=="textInk";
    pr::NodeLayerProbe probe;std::string error;
    ++st.preview.visualProbeCount;
    const bool ok=pr::probeNodeLayer(*n,*st.preview.visualProbeIndex,*st.preview.visualProbeAtlas,options,probe,error);
    const bool beforeValid=ok||probe.reason=="missing_mask_resource"||probe.reason=="unsupported_mask";
    std::string empty="transparent_or_below_threshold";
    if(!image) {
        bool hasText=false;for(auto* c:{n->label(),n->richText()})if(c)hasText|=!pr::strOr(pr::firstNonNull(c->json(),"_N$string","_string"),"").empty();
        if(!hasText)empty="empty_content";
    }
    result["unclipped"]=beforeValid?imageBounds(probe.before,probe.offsetX,probe.offsetY,empty):unavailable(probe.reason.empty()?"probe_failed":probe.reason);
    result["clipped"]=ok?imageBounds(probe.after,probe.offsetX,probe.offsetY,probe.hidden?"hidden":result["unclipped"].value("available",false)?"fully_clipped":empty):unavailable(probe.reason);
    if(keepPixels&&result[requestedClip].value("available",false))st.preview.pixelMasks.put({id,kind,requestedClip},
        prefab_ai::spatial::pixelMask(requestedClip=="clipped"?probe.after:probe.before,int(probe.offsetX),int(probe.offsetY)));
    uint64_t removed=0;
    if(ok)for(size_t i=3;i<probe.before.pixels.size();i+=4)if(probe.before.pixels[i]>=32&&probe.after.pixels[i]<probe.before.pixels[i])++removed;
    result["clipping"]={{"known",ok},{"changed",ok?ordered_json(removed>0):ordered_json(nullptr)},
        {"affectedPixels",ok?ordered_json(removed):ordered_json(nullptr)},{"maskNodes",ordered_json::array()},
        {"includesTextOverflow",!image},{"includesCanvas",true},{"hidden",probe.hidden}};
    for(int mask:probe.maskNodes)result["clipping"]["maskNodes"].push_back(identity(st,mask));
    if(!error.empty())result["diagnostic"]=error;
    return cache[kind]=result;
}
}

prefab_ai::spatial::Shape nodeSpatialShape(WorkspaceState& st,int id,const ordered_json& spec,bool pixels) {
    const auto kind=spec.value("kind",std::string("control")),clip=spec.value("clip",std::string("unclipped"));
    auto facts=layerFacts(st,id,kind,pixels&&kind!="control",clip);
    const auto value=facts.value(clip,unavailable("unsupported_clip"));
    prefab_ai::spatial::Shape out;out.available=value.value("available",false);out.reason=value.value("reason","");out.bounds=value.value("bounds",ordered_json());
    if(out.available&&pixels&&kind!="control") {
        out.pixels=st.preview.pixelMasks.get({id,kind,clip});
        if(!out.pixels){out.available=false;out.reason="sampling_limit";}
    }
    return out;
}

ordered_json nodeBoundsFacts(WorkspaceState& st,int id,const ordered_json& options) {
    auto result=metadata(st,id);result["kinds"]=ordered_json::object();
    const auto kinds=options.value("kinds",ordered_json::array({"control","image","textInk","textVisual","visual"}));
    const auto clips=options.value("clips",ordered_json::array({"unclipped","clipped"}));
    for(const auto& kind:kinds) {
        auto facts=layerFacts(st,id,kind.get<std::string>());auto item=ordered_json::object();
        for(const auto& clip:clips)if(facts.contains(clip.get<std::string>()))item[clip.get<std::string>()]=facts[clip.get<std::string>()];
        if(kind=="control")item=facts;else item["clipping"]=facts["clipping"];
        if(facts.contains("diagnostic"))item["diagnostic"]=facts["diagnostic"];
        result["kinds"][kind.get<std::string>()]=std::move(item);
    }
    return result;
}

ordered_json nodeTextMetrics(WorkspaceState& st,int id) {
    prepareCache(st);auto it=st.preview.textFacts.find(id);if(it!=st.preview.textFacts.end())return it->second;
    auto result=metadata(st,id);result["components"]=ordered_json::array();
    auto* n=previewNode(st,id);
    if(!n||!st.preview.visualProbeIndex){result["available"]=false;result["reason"]="node_not_in_preview";return st.preview.textFacts[id]=result;}
    for(auto* c:{n->label(),n->richText()})if(c) {
        const auto& d=c->json();ordered_json m={{"type",c->type},{"available",false},{"fontSizeUnit","local_px"},
            {"declaredFontSize",pr::numOr(pr::firstNonNull(d,"_fontSize","_N$fontSize"),26)},
            {"overflowMode",pr::intOr(pr::firstNonNull(d,"_N$overflow","_overflow"),0)}};
        m["object"]={{"id",c->sourceIndex},{"token",st.editDocument->objectToken(c->sourceIndex)}};
        if(!n->previewFontFile.empty())m["previewFont"]={{"file",n->previewFontFile},{"offsetY",n->previewFontOffsetY}};
        if (const auto* effective = n->localizedTextFor(*c)) m["effectiveString"] = *effective;
        double width=0,height=0;auto sizes=ordered_json::array();size_t lines=0;
        if(c->type=="cc.RichText"&&n->richLayout) {
            const auto& layout=*n->richLayout;lines=layout.lines.size();height=layout.height;
            // RichLayout.width is the configured wrap box when maxWidth is set.
            // An oversized glyph/image can exceed it; report actual row advances.
            for(double lineWidth:layout.lineWidths)width=std::max(width,lineWidth);
            m["layoutBoxSize"]={{"width",layout.width},{"height",layout.height}};
            std::set<double> unique;for(const auto& line:layout.lines)for(const auto& f:line)if(!f.isImage)unique.insert(f.span.style.size);
            for(double s:unique)sizes.push_back(s);m["available"]=true;
        } else if(c->type=="cc.Label") {
            m["overflowMode"] = pr::effectiveLabelOverflow(d);
            if (st.preview.visualProbeIndex->paths().isHd) {
                m["displayString"] = n->displayedLabelText(*c);
                m["truncated"] = static_cast<bool>(n->labelEllipsis);
            }
            const auto path=pr::resolveLabelFontRefPath(*n,d,*st.preview.visualProbeIndex);
            if(path.size()>=4&&path.substr(path.size()-4)==".fnt") {
                pr::BmFontLayoutOptions o;o.fontSize=m["declaredFontSize"];o.boxWidth=n->width;o.boxHeight=n->height;
                o.lineHeight=pr::numOr(pr::firstNonNull(d,"_N$lineHeight","_lineHeight"),0);o.overflow=m["overflowMode"];
                o.enableWrapText=pr::truthy(pr::firstNonNull(d,"_N$enableWrapText","_enableWrapText"));
                o.spacingX=pr::numOr(pr::firstNonNull(d,"_spacingX","_N$spacingX"),0);
                pr::applyVerticalBmFontOptions(d,o);
                o.inlineLayout=n->wrapLabelLayout.get();
                pr::BmFontLayout layout;const auto font=pr::loadBmFont(path);
                if(font&&pr::measureBmFontText(*font,n->displayedLabelText(*c),o,layout)) {
                    lines=layout.lineWidths.size();width=layout.textWidth;height=layout.textHeight;
                    if(o.vertical)m["layoutBoxSize"]={{"width",layout.contentWidth},{"height",layout.contentHeight}};
                    sizes.push_back(layout.glyphScale*font->fontSize);m["available"]=true;
                }
            } else {
                pr::LabelLayout layout;std::string font;pr::TextRefresh refresh;
                if(n->labelLayout&&n->labelLayout->width==n->width&&n->labelLayout->height==n->height)layout=*n->labelLayout;
                else pr::labelLayoutForNode(n,*st.preview.visualProbeIndex,refresh,layout,font);
                if (layout.measured) {
                    if (layout.vertical) {
                        lines = layout.verticalColumns.size();
                        width = layout.verticalContentWidth;
                        height = layout.verticalContentHeight;
                    } else {
                        lines = layout.lines.size();
                        for (double w : layout.widths) width = std::max(width, w);
                        height = n->wrapLabelLayout ? n->wrapLabelLayout->height
                            : lines ? (lines - 1) * layout.lineStep + layout.fontSize : 0;
                    }
                    sizes.push_back(layout.fontSize);
                    m["available"] = true;
                }
            }
        }
        if(m["available"]==true) {
            m["lineCount"]=lines;m["actualFontSizes"]=sizes;m["actualFontSize"]=sizes.size()==1?sizes[0]:ordered_json(nullptr);
            m["layoutSize"]={{"width",width},{"height",height}};
            m["nodeSize"]={{"width",n->width},{"height",n->height}};
            m["overflow"]={{"x",std::max(0.,width-n->width)},{"y",std::max(0.,height-n->height)}};
        } else m["reason"]="layout_unavailable";
        result["components"].push_back(std::move(m));
    }
    result["available"]=!result["components"].empty();if(result["components"].empty())result["reason"]="no_component";
    else result["clipping"]=layerFacts(st,id,"textVisual")["clipping"];
    return st.preview.textFacts[id]=result;
}

ordered_json semanticMeasurement(WorkspaceState& st,int a,int b,const ordered_json& p) {
    auto endpoint=[&](int id,const char* key) {
        const auto spec=p.value(key,ordered_json::object());const auto kind=spec.value("kind",std::string("control"));
        const auto clip=spec.value("clip",std::string("unclipped"));const auto fallback=spec.value("fallback",std::string("none"));
        auto facts=layerFacts(st,id,kind);auto r=facts.contains(clip)?facts[clip]:unavailable("unsupported_clip");
        r["requestedAvailable"]=r["available"];r["object"]=identity(st,id);r["requested"]={{"kind",kind},{"clip",clip}};
        r["actual"]={{"kind",kind},{"clip",clip}};r["fallbackUsed"]=false;
        if(!r.value("available",false)&&fallback=="control") {
            auto control=layerFacts(st,id,"control")["unclipped"];
            r["fallbackReason"]=r.value("reason","");r["available"]=control["available"];r["bounds"]=control["bounds"];
            if(control.value("available",false)) {r["actual"]={{"kind","control"},{"clip","unclipped"}};r["fallbackUsed"]=true;r.erase("reason");}
            else r["fallbackFailureReason"]=control.value("reason","");
        }
        return r;
    };
    auto result=metadata(st,a);result.erase("object");result["a"]=endpoint(a,"aBounds");result["b"]=endpoint(b,"bBounds");
    result["available"]=result["a"]["available"]==true&&result["b"]["available"]==true;
    result["metrics"]=result["available"]==true?prefab_ai::measurementGeometry(result["a"]["bounds"],result["b"]["bounds"]):ordered_json(nullptr);
    return result;
}
}
