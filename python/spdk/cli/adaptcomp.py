# SPDX-License-Identifier: BSD-3-Clause

from spdk.rpc.cmd_parser import print_json


def add_parser(subparsers):

    def bdev_adaptcomp_create(args):
        print_json(args.client.bdev_adaptcomp_create(
            name=args.name,
            comp_bdev_name=args.comp_bdev_name,
            bypass_bdev_name=args.bypass_bdev_name,
            chunk_size_mb=args.chunk_size_mb))

    p = subparsers.add_parser('bdev_adaptcomp_create',
                              help='Create an adaptcomp virtual bdev')
    p.add_argument('name', help='Name of the adaptcomp bdev')
    p.add_argument('comp_bdev_name', help='Compressed child path bdev name')
    p.add_argument('bypass_bdev_name', help='Bypass/encrypt-only child path bdev name')
    p.add_argument('-c', '--chunk-size-mb', dest='chunk_size_mb', type=int, default=1,
                   help='Chunk size in MiB for route metadata tracking')
    p.set_defaults(func=bdev_adaptcomp_create)

    def bdev_adaptcomp_delete(args):
        args.client.bdev_adaptcomp_delete(name=args.name)

    p = subparsers.add_parser('bdev_adaptcomp_delete',
                              help='Delete an adaptcomp virtual bdev')
    p.add_argument('name', help='Name of the adaptcomp bdev')
    p.set_defaults(func=bdev_adaptcomp_delete)

    def bdev_adaptcomp_get_stats(args):
        print_json(args.client.bdev_adaptcomp_get_stats(name=args.name))

    p = subparsers.add_parser('bdev_adaptcomp_get_stats',
                              help='Get adaptcomp virtual bdev statistics')
    p.add_argument('name', help='Name of the adaptcomp bdev')
    p.set_defaults(func=bdev_adaptcomp_get_stats)
