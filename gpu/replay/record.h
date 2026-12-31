/* Included before everything else (-include) in what calls the driver: the calls that make the GPU work go through record.c first.
 * Only in test builds. */
#pragma once
#ifndef RECORDER
#define mfcs_pipeline_create rec_pipeline_create
#define mfcs_pipeline_create_raw rec_pipeline_create_raw
#define mfcs_pipeline_create_linked rec_pipeline_create_linked
#define mfcs_pipeline_create_with_input rec_pipeline_create_with_input
#define mfcs_pipeline_destroy rec_pipeline_destroy
#define mfcs_dispatch rec_dispatch
#define mfrp_pipeline_create rec_render_create
#define mfrp_pipeline_destroy rec_render_destroy
#define mfrp_pass_begin rec_pass_begin
#define mfrp_draw rec_draw
#define mfrp_pass_count rec_pass_count
#define mfrp_pass_counts rec_pass_counts
#define mfrp_pass_barrier rec_pass_barrier
#define mfrp_pass_set_color_store rec_pass_set_color_store
#define mfrp_pass_set_zs_store rec_pass_set_zs_store
#define mfrp_pass_set_depth_resolve rec_pass_set_depth_resolve
#define mfrp_pass_end rec_pass_end
#define mfrp_pass_end_mip rec_pass_end_mip
#define mfrp_pass_abort rec_pass_abort
#endif
