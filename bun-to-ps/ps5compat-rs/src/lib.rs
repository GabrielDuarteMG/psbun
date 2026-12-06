//! PS5 policy decisions for the Bun port. No I/O beyond what each function documents.

#![deny(unsafe_op_in_unsafe_fn)]
#![cfg_attr(
    not(test),
    deny(
        clippy::unwrap_used,
        clippy::expect_used,
        clippy::panic,
        clippy::undocumented_unsafe_blocks
    )
)]

pub mod creds;
pub mod link;
pub mod paths;
