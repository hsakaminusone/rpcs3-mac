#include <gtest/gtest.h>

#include "Emu/RSX/MTL/MTLRef.h"
#include "util/types.hpp"

#include <utility>

namespace
{
	struct counted_object
	{
		u32 retains = 0;
		u32 releases = 0;

		void retain() { ++retains; }
		void release() { ++releases; }
	};
}

TEST(MTLRef, AdoptOwnsTheReferenceWithoutRetaining)
{
	counted_object object;
	{
		mtl::ref<counted_object> ref = mtl::ref<counted_object>::adopt(&object);
		EXPECT_EQ(ref.get(), &object);
		EXPECT_TRUE(ref);
		EXPECT_EQ(object.retains, 0u);
		EXPECT_EQ(object.releases, 0u);
	}

	EXPECT_EQ(object.releases, 1u);
}

TEST(MTLRef, RetainAddsOwnershipForABorrowedReference)
{
	counted_object object;
	{
		mtl::ref<counted_object> ref = mtl::ref<counted_object>::retain(&object);
		EXPECT_EQ(ref.get(), &object);
		EXPECT_EQ(object.retains, 1u);
		EXPECT_EQ(object.releases, 0u);
	}

	EXPECT_EQ(object.releases, 1u);
}

TEST(MTLRef, CopyRetainsAndMoveTransfers)
{
	counted_object object;
	{
		mtl::ref<counted_object> first = mtl::ref<counted_object>::adopt(&object);
		{
			mtl::ref<counted_object> second = first;
			EXPECT_EQ(second.get(), &object);
			EXPECT_EQ(object.retains, 1u);
		}

		EXPECT_EQ(object.releases, 1u);

		mtl::ref<counted_object> third = std::move(first);
		EXPECT_EQ(third.get(), &object);
		EXPECT_FALSE(first);
		EXPECT_EQ(object.retains, 1u);
		EXPECT_EQ(object.releases, 1u);
	}

	EXPECT_EQ(object.releases, 2u);
}

TEST(MTLRef, AssignmentReleasesTheOldObject)
{
	counted_object old_object;
	counted_object new_object;

	{
		mtl::ref<counted_object> target = mtl::ref<counted_object>::adopt(&old_object);
		mtl::ref<counted_object> source = mtl::ref<counted_object>::adopt(&new_object);
		target = source;

		EXPECT_EQ(target.get(), &new_object);
		EXPECT_EQ(old_object.releases, 1u);
		EXPECT_EQ(new_object.retains, 1u);
		EXPECT_EQ(new_object.releases, 0u);
	}

	EXPECT_EQ(new_object.releases, 2u);
}

TEST(MTLRef, MoveAssignmentTransfersWithoutRetaining)
{
	counted_object old_object;
	counted_object new_object;

	{
		mtl::ref<counted_object> target = mtl::ref<counted_object>::adopt(&old_object);
		mtl::ref<counted_object> source = mtl::ref<counted_object>::adopt(&new_object);
		target = std::move(source);

		EXPECT_EQ(target.get(), &new_object);
		EXPECT_FALSE(source);
		EXPECT_EQ(old_object.releases, 1u);
		EXPECT_EQ(new_object.retains, 0u);
		EXPECT_EQ(new_object.releases, 0u);
	}

	EXPECT_EQ(new_object.releases, 1u);
}

TEST(MTLRef, AdoptingTheSamePointerDropsTheExtraReference)
{
	counted_object object;
	{
		mtl::ref<counted_object> ref = mtl::ref<counted_object>::adopt(&object);
		ref = &object;
		EXPECT_EQ(ref.get(), &object);
		EXPECT_EQ(object.releases, 1u);
	}

	EXPECT_EQ(object.releases, 2u);
}

TEST(MTLRef, ReleaseHandsOutOwnership)
{
	counted_object object;
	counted_object* transferred = nullptr;
	{
		mtl::ref<counted_object> ref = mtl::ref<counted_object>::adopt(&object);
		transferred = ref.release();
		EXPECT_EQ(transferred, &object);
		EXPECT_FALSE(ref);
	}

	EXPECT_EQ(object.releases, 0u);
	transferred->release();
	EXPECT_EQ(object.releases, 1u);
}

TEST(MTLRef, NullIsSafe)
{
	mtl::ref<counted_object> empty;
	EXPECT_FALSE(empty);
	EXPECT_EQ(empty.get(), nullptr);

	mtl::ref<counted_object> other = mtl::ref<counted_object>::adopt(nullptr);
	EXPECT_FALSE(other);

	empty = other;
	EXPECT_FALSE(empty);
}
