/* FreeType modules compiled into libubsubtext (FT_CONFIG_MODULES_H): TrueType and CFF
 * outline drivers with what they need, the autofitter and the anti-aliasing renderer.
 * No Type 1, CID, PFR, BDF, PCF, Windows FNT or monochrome raster module. */
FT_USE_MODULE( FT_Module_Class, autofit_module_class )
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
FT_USE_MODULE( FT_Driver_ClassRec, cff_driver_class )
FT_USE_MODULE( FT_Module_Class, psaux_module_class )
FT_USE_MODULE( FT_Module_Class, psnames_module_class )
FT_USE_MODULE( FT_Module_Class, pshinter_module_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
