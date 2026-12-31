#pragma once
/* PAGE_READONLY data views can acquire PAGE_WRITECOPY per page.
   Shared sections must never get private permissions by this path. */
static int private_data_view(unsigned data_file,unsigned protection) {
    return data_file && protection==2;
}
static int view_write_allowed(int private_view,unsigned protection) {
    return protection==(private_view?8u:4u);
}
