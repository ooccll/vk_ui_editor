/* 最小模块集：只启用 TrueType/OpenType 字形栅格化相关的驱动与渲染器。
 * 由 prefab_render 自带的 ft-config 覆盖 FreeType 默认 ftmodule.h，
 * 其余模块（bdf/pcf/pfr/type1/winfonts/sdf/svg 等）与本工具无关。 */
FT_USE_MODULE( FT_Module_Class, autofit_module_class )
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
FT_USE_MODULE( FT_Driver_ClassRec, cff_driver_class )
FT_USE_MODULE( FT_Module_Class, psaux_module_class )
FT_USE_MODULE( FT_Module_Class, psnames_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_raster1_renderer_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
