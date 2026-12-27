import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from conan_upload_list import packages_to_upload


def recipe(revision, package_ids):
    packages = {package_id: {"revisions": {"prev": {"timestamp": 1.0}}} for package_id in package_ids}
    return {"revisions": {revision: {"timestamp": 1.0, "packages": packages}}}


class PackagesToUploadTest(unittest.TestCase):
    def test_binary_held_by_the_reference_remote_is_left_out_with_its_recipe(self):
        local = {"cmake/4.4.2": recipe("r1", ["tool"])}
        self.assertEqual(packages_to_upload(local, lambda ref, revision: {"tool", "other"}), {})

    def test_binary_the_reference_remote_lacks_is_uploaded_with_its_package_revision(self):
        local = {"arrow/26.0.1": recipe("r1", ["built", "downloaded"])}
        upload = packages_to_upload(local, lambda ref, revision: {"downloaded"})
        packages = upload["arrow/26.0.1"]["revisions"]["r1"]["packages"]
        self.assertEqual(list(packages), ["built"])
        self.assertEqual(packages["built"], {"revisions": {"prev": {"timestamp": 1.0}}})

    def test_recipe_absent_from_the_reference_remote_is_uploaded_whole(self):
        local = {"plotjuggler_sdk/1.2.0": recipe("r1", ["a", "b"])}
        upload = packages_to_upload(local, lambda ref, revision: set())
        self.assertEqual(set(upload["plotjuggler_sdk/1.2.0"]["revisions"]["r1"]["packages"]), {"a", "b"})

    def test_failed_lookup_uploads_nothing_of_that_recipe(self):
        local = {"grpc/1.83.0": recipe("r1", ["built"]), "plotjuggler_sdk/1.2.0": recipe("r1", ["a"])}
        held = {"grpc/1.83.0": None, "plotjuggler_sdk/1.2.0": set()}
        self.assertEqual(list(packages_to_upload(local, lambda ref, revision: held[ref])), ["plotjuggler_sdk/1.2.0"])

    def test_lookup_is_per_recipe_revision(self):
        asked = []

        def held(ref, revision):
            asked.append((ref, revision))
            return {"x"} if revision == "old" else set()

        local = {"zlib/1.3.2": {"revisions": {**recipe("old", ["x"])["revisions"], **recipe("new", ["x"])["revisions"]}}}
        self.assertEqual(list(packages_to_upload(local, held)["zlib/1.3.2"]["revisions"]), ["new"])
        self.assertEqual(asked, [("zlib/1.3.2", "old"), ("zlib/1.3.2", "new")])

    def test_recipe_without_binaries_is_not_looked_up(self):
        local = {"autoconf/2.71": {"revisions": {"r1": {"timestamp": 1.0}}}}
        self.assertEqual(packages_to_upload(local, lambda ref, revision: self.fail("looked up")), {})


if __name__ == "__main__":
    unittest.main()
