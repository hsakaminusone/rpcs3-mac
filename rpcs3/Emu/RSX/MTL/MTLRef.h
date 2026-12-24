#pragma once

#include <cstddef>
#include <utility>

namespace mtl
{
	// An owning reference to a Metal-cpp object.  The constructors that take a
	// raw pointer adopt a +1 reference, matching what alloc/init, new* and Create*
	// return.  Use retain() for a +0 reference from a property getter, and use
	// release() to hand ownership back to a raw callback or API that expects a
	// +1 owner without a wrapper.
	template <class T>
	class ref
	{
	public:
		ref() = default;
		ref(std::nullptr_t) {}

		// Adopt an owned reference.  The caller must not release `p` afterwards.
		explicit ref(T* p) : m_p(p) {}

		ref(const ref& other) : m_p(other.m_p)
		{
			if (m_p)
			{
				m_p->retain();
			}
		}

		ref(ref&& other) noexcept : m_p(std::exchange(other.m_p, nullptr)) {}

		~ref()
		{
			reset();
		}

		static ref adopt(T* p)
		{
			return ref(p);
		}

		// Take an additional reference to a +0 object.
		static ref retain(T* p)
		{
			if (p)
			{
				p->retain();
			}

			return ref(p);
		}

		ref& operator=(const ref& other)
		{
			if (this != &other)
			{
				reset();
				m_p = other.m_p;

				if (m_p)
				{
					m_p->retain();
				}
			}

			return *this;
		}

		ref& operator=(ref&& other) noexcept
		{
			if (this != &other)
			{
				reset(std::exchange(other.m_p, nullptr));
			}

			return *this;
		}

		// Adopt an owned reference.
		ref& operator=(T* p)
		{
			reset(p);
			return *this;
		}

		void reset(T* p = nullptr)
		{
			if (p == m_p)
			{
				// Adopting another reference to the same object still has to drop
				// the reference it was handed; the wrapper keeps its own.
				if (p)
				{
					p->release();
				}

				return;
			}

			T* const old = std::exchange(m_p, p);

			if (old)
			{
				old->release();
			}
		}

		// Hand the owned reference out without releasing it.
		T* release()
		{
			return std::exchange(m_p, nullptr);
		}

		T* get() const
		{
			return m_p;
		}
		T* operator->() const
		{
			return m_p;
		}
		T& operator*() const
		{
			return *m_p;
		}
		operator T*() const
		{
			return m_p;
		}
		explicit operator bool() const
		{
			return m_p != nullptr;
		}

		void swap(ref& other) noexcept
		{
			std::swap(m_p, other.m_p);
		}

	private:
		T* m_p = nullptr;
	};
} // namespace mtl
