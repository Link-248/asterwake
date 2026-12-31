"""Exercise texture replay using host-controlled fence and descriptor operations."""
from prepare.tests.vka_replay import REPO as DM, VKA, run_replay, run_texture
import tempfile
import unittest
from pathlib import Path


class ReplayTextures(unittest.TestCase):
    def test_partial_texture_pages(self):
        run_texture("partial")
        run_texture("partial", "bands")

    def test_cpu_restores_pre_gpu_texture_bytes(self):
        for case in ("back", "apply", "fill", "land"):
            with self.subTest(case=case):
                run_texture("restore", case)

    def test_sparse_usage_with_view_formats(self):
        run_texture("sparse_usage")

    def test_saver_limits_staging_between_load_polls(self):
        run_texture("load_staging")

    def test_sparse_size_limit_then_transient_failure(self):
        run_texture("sparse_floor")

    def test_sparse_volume_staging(self):
        run_texture("volume")

    def test_sparse_upload_retry_without_guest_writes(self):
        for scenario in range(1, 25):
            with self.subTest(scenario=scenario):
                run_texture("sparse_retry", str(scenario))

    def test_soft_copy_restores_only_missing_levels_from_storage(self):
        run_texture("soft_copy")

    def test_soft_cpu_copy_keeps_old_image_on_upload_failure(self):
        run_texture("soft_cpu")

    def test_soft_array_comes_back_whole_when_memory_allows(self):
        run_texture("soft_arrays")

    def test_region_writes_after_gpu_copy(self):
        run_texture("region_writes")

    def test_linear_read_after_writeback(self):
        run_texture("linear_read")

    def test_sparse_read_texels_region(self):
        run_texture("sparse_read")

    def test_keep_global_tables_until_their_last_reader_finishes(self):
        run_texture("kept_maps")

    def test_many_writers_and_changing_pool_tables(self):
        run_texture("raw")

    def test_counter_replay(self):
        for case in ("stamps", "measured", "depth", "unlogged"):
            with self.subTest(case=case):
                run_replay("counters", case, sources=(VKA / "vka_query.c", VKA / "vka_drawargs.c"))

    def test_integer_clear_uses_the_actual_attachment_type(self):
        run_texture("integer_views")

    def test_pending_uniform_writes(self):
        for name in ("image_handle", "storage_pointer", "write_ranges", "writable_arena", "handle_table"):
            with self.subTest(name=name):
                run_texture("uniforms", name)

    def test_large_image_room(self):
        for scenario in ("", "dry", "oom", "start", "shared", "off_spare", "normal_spare", "strong_spare"):
            with self.subTest(scenario=scenario):
                run_texture("image_room", scenario)

    def test_saver_returns(self):
        run_texture("saver_returns")

    def test_pending_texture_update_keeps_placed_storage(self):
        run_texture("placed_update")

    def test_mip_writeback_checks_actual_segment_bits_and_retains_readers(self):
        run_texture("mip_bitmap")

    def test_edge_reads_under_shared_writes(self):
        run_texture("dirty_edges")

    def test_late_hash_skip_invalidates_baseline(self):
        run_texture("late_skip_matrix")

    def test_grid_copies_opt_in(self):
        run_replay("mem_policy")

    def test_mip_copy_after_shared_block_fault(self):
        run_texture("mip_exclusive")

    def test_rejected_published_map_cannot_block_new_storage(self):
        run_texture("reject_published")

    def test_parked_map_honors_new_contents_and_pool_lifetime(self):
        run_texture("park_contents")

    def test_publish_only_the_committing_draw(self):
        run_texture("publish_draw")

    def test_repeated_colour_views_follow_the_writing_slots(self):
        run_texture("repeated_colour")

    def test_scissored_clears_keep_order_across_the_render_area(self):
        run_texture("clear_order")

    def test_ordered_clear_follows_shader_reads_of_the_same_attachment(self):
        run_texture("sample_then_clear")

    def test_dirty_published_chain_taken_over_before_paint(self):
        run_texture("takeover", "0")
        run_texture("takeover", "1")

    def test_published_storage_refreshes_only_older_views_after_completion(self):
        for keep_sorted in ("0", "1"):
            run_texture("refresh_views", keep_sorted)
            run_texture("refresh_views", keep_sorted, "no_index")

    def test_mip_copy_requires_matching_storage_and_no_newer_writes(self):
        run_texture("mip_copy")

    def test_mip_snapshot_only_supplies_the_current_copy(self):
        run_texture("restore_current")

    def test_atlas_feedback(self):
        run_texture("atlas_load")

    def test_first_draw_after_replacing_a_sampled_slot(self):
        for scenario in ("parked", "in_flight", "existing", "ready"):
            with self.subTest(scenario=scenario):
                run_texture("replace_slot", scenario)

    def test_slots_of_destroyed_images(self):
        run_texture("destroyed_slots")

    def test_pressure_returns_free_heap(self):
        run_replay("mem_policy", "heap")

    def test_ordinary_drain(self):
        run_replay("drain", "ordinary")

    def test_load_drain(self):
        for scenario in ("load", "limits"):
            with self.subTest(scenario=scenario):
                run_replay("drain", scenario)

    def test_load_block_fit(self):
        run_replay("imem", "load_fit")

    def test_block_made_ahead(self):
        run_replay("imem", "blocks")

    def test_last_zero_image_retires_during_failed_bind(self):
        run_replay("imem", "zero_bind")

    def test_larger_images_take_space_in_blocks(self):
        run_replay("imem", "holes")

    def test_zero_shared_memory_is_used_again(self):
        run_replay("imem", "zeros")

    def test_memory_of_large_textures_ahead(self):
        run_replay("imem", "ahead")

    def test_mixed_image_backing(self):
        run_replay("imem", "mixed")

    def test_memory_sample_owners(self):
        run_replay("imem", "owners")

    def test_empty_block_on_allocation_failure(self):
        run_replay("imem", "oom")

    def test_pressure_during_spare_release(self):
        run_replay("imem", "spare_pressure")

    def test_upload_batch_claims(self):
        run_texture("batch_claims")

    def test_strong_parked_map(self):
        run_texture("parked_slot")

    def test_later_buffer_failure(self):
        for full, reason in (("0", "could not make a mapped block, 4194304 bytes, 0 of 16 blocks"),
                             ("1", "no block fits, 256 bytes, 16 of 16 blocks")):
            log = run_texture("later_space", full, capture=True)
            self.assertEqual(log.count("draws made up later:"), 1)
            self.assertIn(reason, log)

    def test_bound_alias_does_not_overwrite_or_redraw(self):
        run_texture("bound_alias")

    def test_gpu_prune_regret(self):
        run_texture("gpu_regret")

    def test_pool_refresh_keeps_pending_readers_and_registration(self):
        for scenario in ("", "duplicates", "alias", "both", "registration", "uploaded"):
            with self.subTest(scenario=scenario):
                run_texture("pooled_views", scenario)

    def test_pending_texture_ids_reusable_after_prune(self):
        run_texture("pending_ids")

    def test_sampler_startup_policy(self):
        for expanded in ("0", "1"):
            run_texture("sampler_startup", expanded)

    def test_separate_sampler_formats(self):
        run_texture("paired")

    def test_storage_copy_outside_render_pass(self):
        for delayed in ("1", "2"):
            with self.subTest(delayed=delayed):
                run_texture("screen_reuse", delayed)

    def test_screen_image_reused_during_present(self):
        run_texture("screen_reuse")

    def test_buffer_pool_log(self):
        self.assertIn("ID 5 slot write", run_texture("buffer_log", capture=True))

    def test_expired_buffer_slot(self):
        for replace in ("0", "1", "2", "3", "4", "5"):
            with self.subTest(replace=replace):
                run_texture("buffer_expired", replace)

    def test_buffer_pool_lifetime(self):
        run_replay("tbuf", "pool")

    def test_buffer_image_numeric_class(self):
        run_replay("tbuf", "numeric")

    def test_texel_buffer_without_image_support(self):
        run_replay("texel", sources=(DM / 'runtime/gpu/nvn_tex.c',))

    def test_virtual_buffer_image_sees_a_write_to_its_physical_page(self):
        run_replay("tbuf", "virtual_copy")

    def test_returning_buffer_copy_is_not_published_to_earlier_dispatches(self):
        run_replay("tbuf", "returning_copy")

    def test_buffer_image_loses_its_backing(self):
        run_replay("tbuf", "lost_backing")

    def test_buffer_images_drop_move_and_limits(self):
        run_replay("tbuf", "limits")

    def test_buffer_texture_reads_zero_past_its_last_row(self):
        run_replay("tbuf", "last_row")

    def test_which_buffer_textures_get_a_slot(self):
        run_replay("tbuf", "slots")

    def test_lists_over_the_games_memory(self):
        run_replay("tbuf_direct")

    def test_all_layers_in_few_regions(self):
        run_texture("layers")

    def test_rotating_direct_pools(self):
        run_texture("rotating")
        run_texture("rotating", "fragmented")

    def test_keep_windows_follow_out_of_ram(self):
        run_texture("keep_windows")

    def test_only_measured_play_can_turn_off_automatic_ram_saver(self):
        for case, expected in [('missing', 0), ('partial', 0), ('gap', 0),
                               ('pause', 0), ('recover', 2), ('light', 2),
                               ('rise', 0), ('budget', 1), ('prior', 1),
                               ('prior_fit', 0), ('prior_need', 1),
                               ('pinned', 2), ('pretend', 2)]:
            with self.subTest(case=case), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / 'game.mem'
                if case in ('prior', 'prior_need'):
                    path.write_text('1\n')
                if case in ('prior_fit', 'pinned', 'pretend'):
                    path.write_text('2\n')
                log = run_texture("memory_note", str(path.with_suffix('')), case, capture=True)
                self.assertEqual(int(path.read_text()) if path.exists() else 0, expected)
                if case in ('light', 'recover'):
                    self.assertIn("fits easily", log)
                if case == 'prior':
                    self.assertNotIn("fits easily", log)

    def test_clearing_explicit_off_restores_automatic_ram_saver(self):
        run_texture("live_saver")
        run_texture("live_saver", "budget")

    def test_automatic_texture_detail_follows_memory_pressure(self):
        log = run_texture("automatic_detail", capture=True)
        samples = [line for line in log.splitlines() if "RAM saver: budget" in line]
        self.assertIn("soft threshold no, 0 soft textures (0.0 MiB omitted)", samples[0])
        self.assertEqual(sum("soft threshold yes, 6 soft textures (15.0 MiB omitted)" in s for s in samples), 10)
        self.assertIn("working set 960 MiB", samples[-1])
        self.assertIn("MemAvailable n/a, PSI some10 n/a", samples[0])
        self.assertIn("sample frame 102,", samples[0])
        self.assertIn("sample frame 1252,", samples[-1])
        self.assertIn("MemAvailable 715 MiB, PSI some10 4.25%", samples[-1])
        self.assertIn("base limit 1024 MiB, keep 960 MiB", samples[-1])
        self.assertIn("total evicted 432.0 MiB", samples[-1])
        self.assertIn("saver evicted 0 images", samples[-1])
        self.assertLessEqual(max(map(len, samples)), 640)  # LogDigest

    def test_area_trim_does_not_reduce_texture_detail(self):
        run_texture("loading_detail")

    def test_ram_saver_starts_with_softer_textures(self):
        run_texture("saver_detail")


if __name__ == "__main__":
    unittest.main()
