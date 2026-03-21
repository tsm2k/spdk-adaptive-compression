#  SPDX-License-Identifier: BSD-3-Clause
#  All rights reserved.

from spdk.rpc.cmd_parser import print_json


def add_parser(subparsers):

    def bdev_compress_create(args):
        print_json(args.client.bdev_compress_create(
            base_bdev_name=args.base_bdev_name,
            pm_path=args.pm_path,
            lb_size=args.lb_size,
            comp_algo=args.comp_algo,
            comp_level=args.comp_level))

    p = subparsers.add_parser('bdev_compress_create', help='Create a compress virtual bdev')
    p.add_argument('base_bdev_name', help='Name of the base bdev')
    p.add_argument('pm_path', help='Path to persistent memory file/device')
    p.add_argument('-l', '--lb-size', dest='lb_size', type=int,
                   help='Logical block size for the compressed device')
    p.add_argument('-a', '--comp-algo', dest='comp_algo',
                   choices=['deflate', 'lz4'],
                   help='Compression algorithm')
    p.add_argument('-L', '--comp-level', dest='comp_level', type=int,
                   help='Compression level')
    p.set_defaults(func=bdev_compress_create)

    def bdev_compress_delete(args):
        args.client.bdev_compress_delete(name=args.name)

    p = subparsers.add_parser('bdev_compress_delete', help='Delete a compress virtual bdev')
    p.add_argument('name', help='Name of the compress vbdev')
    p.set_defaults(func=bdev_compress_delete)

    def bdev_compress_get_orphans(args):
        print_json(args.client.bdev_compress_get_orphans(name=args.name))

    p = subparsers.add_parser('bdev_compress_get_orphans',
                              help='Get compress vbdevs whose pmem backing is missing')
    p.add_argument('name', nargs='?', help='Compress vbdev name (optional)')
    p.set_defaults(func=bdev_compress_get_orphans)
